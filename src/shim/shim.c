/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Minimal preloaded shim for the eBPF keyboard backend.
 *
 * Responsibilities:
 *   - report an eligible display socket FD to the daemon over SCM_RIGHTS so
 *     the daemon can register it in SOCKHASH and immediately close the FD;
 *   - replace a compositor-provided wl_keyboard.keymap FD with the extended
 *     keymap the daemon builds.
 *
 * Everything is best effort and fail-open.  There is no close() interposer
 * and no constructor descriptor scan.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "ebpf/fd-protocol.h"
#include "ebpf/keymap-event.h"
#include "activation.h"
#include "keymap-cache.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

enum {
    TD_TRACKED_SOCKETS  = 8,
    TD_KEYMAP_BUDGET_MS = 20,
};

struct tracked_socket {
    _Atomic int      fd;
    _Atomic uint64_t inode;
    _Atomic int      family;
    _Atomic int      reported;
    _Atomic uint32_t wire_remaining;
    _Atomic uint32_t wire_header_len;
    unsigned char    wire_header[8];
    _Atomic int      wire_busy;
};

static struct tracked_socket tracked[TD_TRACKED_SOCKETS];
static _Atomic int           owner_pid;
// All access to notify_fd is serialized. A contending or reentrant hook
// skips optional work rather than blocking the application's thread.
static _Atomic int           notify_busy;
static int                   notify_fd = -1;
static _Atomic int           keymap_exchange_busy = 0;

typedef int (*connect_fn)(int, const struct sockaddr*, socklen_t);
typedef ssize_t (*recvmsg_fn)(int, struct msghdr*, int);
static _Atomic(connect_fn)                     real_connect;
static _Atomic(recvmsg_fn)                     real_recvmsg;

__attribute__((visibility("default"))) int     connect(int fd, const struct sockaddr* addr, socklen_t len);
__attribute__((visibility("default"))) ssize_t recvmsg(int fd, struct msghdr* msg, int flags);

static void                                    reset_after_fork(void);
static int                                     send_message(uint32_t family, uint64_t inode, uint32_t base, uint32_t count, uint32_t reserved, uint32_t policy_generation, int fd, uint32_t reserved2);
static int                                     socket_inode(int fd);
static void                                    track_socket(int fd, int family);
static void                                    mark_reported(int fd, uint64_t inode);

static uint64_t                                monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ((uint64_t)ts.tv_sec * 1000ULL) + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void resolve_symbols(void) {
    connect_fn c = (connect_fn)dlsym(RTLD_NEXT, "connect");
    if (c == &connect)
        c = NULL;
    atomic_store_explicit(&real_connect, c, memory_order_release);
    recvmsg_fn r = (recvmsg_fn)dlsym(RTLD_NEXT, "recvmsg");
    if (r == &recvmsg)
        r = NULL;
    atomic_store_explicit(&real_recvmsg, r, memory_order_release);
}

static int notify_try_lock(void) {
    int expected = 0;
    return atomic_compare_exchange_strong_explicit(&notify_busy, &expected, 1,
                                                   memory_order_acquire, memory_order_relaxed);
}

static void notify_unlock(void) {
    atomic_store_explicit(&notify_busy, 0, memory_order_release);
}

static void notify_close_locked(void) {
    const int fd = notify_fd;
    notify_fd = -1;
    if (fd >= 0)
        close(fd);
}

static void reset_after_fork(void) {
    const int pid      = (int)getpid();
    int       previous = atomic_load_explicit(&owner_pid, memory_order_acquire);
    if (previous == pid)
        return;
    if (!atomic_compare_exchange_strong_explicit(&owner_pid, &previous, pid, memory_order_acq_rel, memory_order_acquire))
        return;
    atomic_store_explicit(&keymap_exchange_busy, 0, memory_order_release);
    // Only the child can see the previous owner after fork. Do not inherit
    // a busy flag held by a thread that was not copied into the child.
    notify_close_locked();
    notify_unlock();
    for (int i = 0; i < TD_TRACKED_SOCKETS; ++i) {
        atomic_store_explicit(&tracked[i].fd, -1, memory_order_release);
        atomic_store_explicit(&tracked[i].inode, 0, memory_order_release);
        atomic_store_explicit(&tracked[i].family, 0, memory_order_release);
        atomic_store_explicit(&tracked[i].reported, 0, memory_order_release);
        atomic_store_explicit(&tracked[i].wire_remaining, 0, memory_order_release);
        atomic_store_explicit(&tracked[i].wire_header_len, 0, memory_order_release);
        atomic_store_explicit(&tracked[i].wire_busy, 0, memory_order_release);
    }
}

static int send_raw(int sock, uint32_t family, uint64_t inode, uint32_t base, uint32_t count, uint32_t reserved, uint32_t policy_generation, int fd, uint32_t reserved2) {
    struct td_ebpf_fd_message message;
    memset(&message, 0, sizeof(message));
    message.version           = TD_EBPF_FD_VERSION;
    message.family            = family;
    message.pid               = (int32_t)getpid();
    message.inode             = inode;
    message.base              = base;
    message.count             = count;
    message.reserved          = reserved;
    message.policy_generation = policy_generation;
    message.reserved2         = reserved2;

    struct iovec  iov = {.iov_base = &message, .iov_len = sizeof(message)};
    struct msghdr header;
    memset(&header, 0, sizeof(header));
    header.msg_iov    = &iov;
    header.msg_iovlen = 1;
    char control[CMSG_SPACE(sizeof(int))];
    if (fd >= 0) {
        memset(control, 0, sizeof(control));
        header.msg_control    = control;
        header.msg_controllen = sizeof(control);
        struct cmsghdr* cmsg  = CMSG_FIRSTHDR(&header);
        cmsg->cmsg_level      = SOL_SOCKET;
        cmsg->cmsg_type       = SCM_RIGHTS;
        cmsg->cmsg_len        = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(cmsg), &fd, sizeof(int));
    }
    return (int)sendmsg(sock, &header, MSG_NOSIGNAL | MSG_DONTWAIT);
}

static int notify_socket_locked(void) {
    int fd = notify_fd;
    if (fd >= 0)
        return fd;
    struct sockaddr_un address;
    const socklen_t    address_len = td_ebpf_fd_address(&address);
    if (address_len == 0)
        return -1;
    fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0)
        return -1;
    if (connect(fd, (const struct sockaddr*)&address, address_len) != 0) {
        close(fd);
        return -1;
    }
    struct ucred peer;
    socklen_t    peer_len = sizeof(peer);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &peer_len) != 0 || peer_len != sizeof(peer) || peer.uid != getuid() || peer.pid == getpid()) {
        close(fd);
        return -1;
    }
    notify_fd = fd;
    /* A restarted daemon lost the socket registry.  Replay only sockets
     * whose descriptor still has the recorded inode; a recycled fd number
     * must never report an unrelated socket. */
    for (int i = 0; i < TD_TRACKED_SOCKETS; ++i) {
        const int      tfd  = atomic_load_explicit(&tracked[i].fd, memory_order_acquire);
        const uint64_t tino = atomic_load_explicit(&tracked[i].inode, memory_order_acquire);
        const int      fam  = atomic_load_explicit(&tracked[i].family, memory_order_acquire);
        if (tfd < 0 || tino == 0)
            continue;
        struct stat st;
        if (fstat(tfd, &st) != 0 || (uint64_t)st.st_ino != tino)
            continue;
        if (send_raw(fd, (uint32_t)fam, tino, 0, 0, 0, 0, tfd, 0) >= 0)
            atomic_store_explicit(&tracked[i].reported, 1, memory_order_release);
    }
    return fd;
}

static void mark_all_unreported(void) {
    for (int i = 0; i < TD_TRACKED_SOCKETS; ++i)
        atomic_store_explicit(&tracked[i].reported, 0, memory_order_release);
}

static void check_notify_alive(void) {
    if (!notify_try_lock())
        return;
    if (notify_fd >= 0) {
        char byte = 0;
        const ssize_t n = recv(notify_fd, &byte, 1, MSG_PEEK | MSG_DONTWAIT);
        if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
            notify_close_locked();
            mark_all_unreported();
        }
    }
    notify_unlock();
}

static int send_message_locked(uint32_t family, uint64_t inode, uint32_t base, uint32_t count, uint32_t reserved,
                               uint32_t policy_generation, int fd, uint32_t reserved2) {
    const int sock = notify_socket_locked();
    if (sock < 0)
        return -1;
    const int sent = send_raw(sock, family, inode, base, count, reserved, policy_generation, fd, reserved2);
    if (sent < 0) {
        const int error = errno;
        notify_close_locked();
        if (error == EPIPE || error == ECONNRESET || error == ENOTCONN)
            mark_all_unreported();
    }
    return sent;
}

static int send_message(uint32_t family, uint64_t inode, uint32_t base, uint32_t count, uint32_t reserved,
                        uint32_t policy_generation, int fd, uint32_t reserved2) {
    if (!notify_try_lock())
        return -1;
    const int result = send_message_locked(family, inode, base, count, reserved, policy_generation, fd, reserved2);
    notify_unlock();
    return result;
}

/* Report a display socket and wait for the daemon to finish arming the BPF
 * capture.  Without this barrier a fast client can reach
 * wl_seat.get_keyboard() before the daemon processes the report, so the
 * kernel misses the only request that identifies the wl_keyboard object and
 * focus tracking never starts.  The wait is bounded and fails open. */
static int send_message_ack(uint32_t family, uint64_t inode, int fd) {
    if (!notify_try_lock())
        return -1;
    const int sock = notify_socket_locked();
    if (sock < 0) {
        notify_unlock();
        return -1;
    }
    const int sent = send_raw(sock, family, inode, 0, 0, TD_EBPF_FD_ACK_FLAG, 0, fd, 0);
    if (sent < 0) {
        const int error = errno;
        notify_close_locked();
        if (error == EPIPE || error == ECONNRESET || error == ENOTCONN)
            mark_all_unreported();
        notify_unlock();
        return sent;
    }
    const uint64_t deadline = monotonic_ms() + 10U;
    for (;;) {
        const uint64_t now = monotonic_ms();
        if (now >= deadline)
            break;
        struct pollfd pfd = {.fd = sock, .events = POLLIN, .revents = 0};
        const int      ready = poll(&pfd, 1, (int)(deadline - now));
        if (ready < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (ready == 0)
            break;
        struct td_ebpf_fd_message reply;
        const ssize_t received = recv(sock, &reply, sizeof(reply), MSG_DONTWAIT);
        if (received < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
                continue;
            notify_close_locked();
            mark_all_unreported();
            break;
        }
        if (received == 0) {
            notify_close_locked();
            mark_all_unreported();
            break;
        }
        if (received == (ssize_t)sizeof(reply) && reply.version == TD_EBPF_FD_VERSION && reply.family == TD_EBPF_FAMILY_ACK && reply.inode == inode)
            break;
    }
    notify_unlock();
    return sent;
}

static int socket_inode(int fd) {
    struct stat status;
    if (fstat(fd, &status) != 0)
        return 0;
    return (int)status.st_ino;
}

static void track_socket(int fd, int family) {
    const int inode = socket_inode(fd);
    if (inode == 0)
        return;
    int slot = -1;
    for (int i = 0; i < TD_TRACKED_SOCKETS; ++i) {
        if (atomic_load_explicit(&tracked[i].fd, memory_order_acquire) == fd) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        for (int i = 0; i < TD_TRACKED_SOCKETS; ++i) {
            if (atomic_load_explicit(&tracked[i].fd, memory_order_acquire) < 0) {
                slot = i;
                break;
            }
        }
    }
    if (slot < 0)
        slot = 0;
    atomic_store_explicit(&tracked[slot].fd, fd, memory_order_release);
    atomic_store_explicit(&tracked[slot].inode, (uint64_t)inode, memory_order_release);
    atomic_store_explicit(&tracked[slot].family, family, memory_order_release);
    atomic_store_explicit(&tracked[slot].reported, 0, memory_order_release);
    atomic_store_explicit(&tracked[slot].wire_remaining, 0, memory_order_release);
    atomic_store_explicit(&tracked[slot].wire_header_len, 0, memory_order_release);
    atomic_store_explicit(&tracked[slot].wire_busy, 0, memory_order_release);
}

static int tracked_index(int fd) {
    for (int i = 0; i < TD_TRACKED_SOCKETS; ++i) {
        if (atomic_load_explicit(&tracked[i].fd, memory_order_acquire) != fd)
            continue;
        const uint64_t inode = atomic_load_explicit(&tracked[i].inode, memory_order_acquire);
        struct stat    st;
        if (inode == 0 || fstat(fd, &st) != 0 || (uint64_t)st.st_ino != inode) {
            atomic_store_explicit(&tracked[i].fd, -1, memory_order_release);
            atomic_store_explicit(&tracked[i].inode, 0, memory_order_release);
            atomic_store_explicit(&tracked[i].family, 0, memory_order_release);
            atomic_store_explicit(&tracked[i].reported, 0, memory_order_release);
            atomic_store_explicit(&tracked[i].wire_remaining, 0, memory_order_release);
            atomic_store_explicit(&tracked[i].wire_header_len, 0, memory_order_release);
            atomic_store_explicit(&tracked[i].wire_busy, 0, memory_order_release);
            return -1;
        }
        return i;
    }
    return -1;
}

static uint64_t tracked_inode(int fd) {
    const int slot = tracked_index(fd);
    return slot >= 0 ? atomic_load_explicit(&tracked[slot].inode, memory_order_acquire) : 0;
}

static void wire_feed_locked(struct tracked_socket* t, const unsigned char* data, size_t len) {
    size_t   offset     = 0;
    uint32_t remaining  = atomic_load_explicit(&t->wire_remaining, memory_order_relaxed);
    uint32_t header_len = atomic_load_explicit(&t->wire_header_len, memory_order_relaxed);
    while (offset < len) {
        if (remaining > 0) {
            const size_t take = remaining < (len - offset) ? remaining : (len - offset);
            remaining -= (uint32_t)take;
            offset += take;
            continue;
        }
        const size_t need = 8U - header_len;
        const size_t take = need < (len - offset) ? need : (len - offset);
        memcpy(t->wire_header + header_len, data + offset, take);
        header_len += (uint32_t)take;
        offset += take;
        if (header_len < 8U)
            break;
        uint32_t word = 0;
        memcpy(&word, t->wire_header + 4, sizeof(word));
        const uint32_t size = word >> 16U;
        if (size < 8U || size > 65532U || (size % 4U) != 0U) {
            remaining  = 0;
            header_len = 0;
            break;
        }
        header_len = 0;
        remaining  = size - 8U;
    }
    atomic_store_explicit(&t->wire_remaining, remaining, memory_order_relaxed);
    atomic_store_explicit(&t->wire_header_len, header_len, memory_order_relaxed);
}

static void wire_advance(int fd, const struct msghdr* msg, ssize_t received, uint32_t* start_remaining, uint32_t* start_header_len, unsigned char start_header[8]) {
    *start_remaining  = 0;
    *start_header_len = 0;
    memset(start_header, 0, 8);
    if (msg == NULL || received <= 0)
        return;
    const int slot = tracked_index(fd);
    if (slot < 0 || atomic_load_explicit(&tracked[slot].family, memory_order_acquire) != TD_EBPF_FAMILY_WAYLAND) {
        *start_header_len = 0xFFU;
        return;
    }
    if (atomic_exchange_explicit(&tracked[slot].wire_busy, 1, memory_order_acquire) != 0) {
        *start_header_len = 0xFFU;
        return;
    }
    *start_remaining  = atomic_load_explicit(&tracked[slot].wire_remaining, memory_order_relaxed);
    *start_header_len = atomic_load_explicit(&tracked[slot].wire_header_len, memory_order_relaxed);
    if (*start_header_len > 0U && *start_header_len < 8U)
        memcpy(start_header, tracked[slot].wire_header, *start_header_len);
    size_t consumed = 0;
    for (size_t i = 0; i < msg->msg_iovlen && consumed < (size_t)received; ++i) {
        const struct iovec* iov = &msg->msg_iov[i];
        if (iov->iov_base == NULL || iov->iov_len == 0)
            continue;
        size_t take = iov->iov_len;
        if (take > (size_t)received - consumed)
            take = (size_t)received - consumed;
        wire_feed_locked(&tracked[slot], (const unsigned char*)iov->iov_base, take);
        consumed += take;
    }
    atomic_store_explicit(&tracked[slot].wire_busy, 0, memory_order_release);
}

static int tracked_family(int fd) {
    for (int i = 0; i < TD_TRACKED_SOCKETS; ++i) {
        if (atomic_load_explicit(&tracked[i].fd, memory_order_acquire) == fd)
            return atomic_load_explicit(&tracked[i].family, memory_order_acquire);
    }
    return 0;
}

static int tracked_reported(int fd) {
    for (int i = 0; i < TD_TRACKED_SOCKETS; ++i) {
        if (atomic_load_explicit(&tracked[i].fd, memory_order_acquire) == fd)
            return atomic_load_explicit(&tracked[i].reported, memory_order_acquire) != 0;
    }
    return 0;
}

static void mark_reported(int fd, uint64_t inode) {
    for (int i = 0; i < TD_TRACKED_SOCKETS; ++i) {
        if (atomic_load_explicit(&tracked[i].fd, memory_order_acquire) == fd && atomic_load_explicit(&tracked[i].inode, memory_order_acquire) == inode) {
            atomic_store_explicit(&tracked[i].reported, 1, memory_order_release);
            return;
        }
    }
}

static int is_wayland_path(const char* path) {
    const char* display = getenv("WAYLAND_DISPLAY");
    if (display == NULL || display[0] == 0)
        display = "wayland-0";
    if (strcmp(path, display) == 0)
        return 1;
    if (display[0] == '/')
        return 0;
    const char* slash = strrchr(path, '/');
    return slash != NULL && strcmp(slash + 1, display) == 0;
}

static int is_x11_path(const char* path) {
    static const char prefix[] = "/tmp/.X11-unix/X";
    if (strncmp(path, prefix, sizeof(prefix) - 1) != 0)
        return 0;
    const char* number = path + sizeof(prefix) - 1;
    if (*number == 0)
        return 0;
    for (const char* p = number; *p != 0; ++p)
        if (*p < '0' || *p > '9')
            return 0;
    return 1;
}

static int is_x11_abstract(const char* name, size_t length) {
    static const char prefix[]   = "/tmp/.X11-unix/X";
    const size_t      prefix_len = sizeof(prefix) - 1;
    if (length < prefix_len || strncmp(name, prefix, prefix_len) != 0)
        return 0;
    const char*  number = name + prefix_len;
    const size_t digits = length - prefix_len;
    if (digits == 0)
        return 0;
    for (size_t i = 0; i < digits; ++i)
        if (number[i] < '0' || number[i] > '9')
            return 0;
    return 1;
}

static int is_wayland_abstract(const char* name, size_t length) {
    char        display[108];
    const char* env = getenv("WAYLAND_DISPLAY");
    if (env == NULL || env[0] == 0)
        env = "wayland-0";
    const size_t display_len = strnlen(env, sizeof(display) - 1);
    memcpy(display, env, display_len);
    display[display_len] = 0;
    if (display[0] == '/')
        return 0;
    if (length == display_len && memcmp(name, display, display_len) == 0)
        return 1;
    for (size_t i = length; i > 0; --i)
        if (name[i - 1] == '/')
            return i <= length && (length - i) == display_len && memcmp(name + i, display, display_len) == 0;
    return 0;
}

static uint32_t classify(const struct sockaddr* address, socklen_t length) {
    if (address == NULL || length <= offsetof(struct sockaddr_un, sun_path) ||
        length > sizeof(struct sockaddr_un) || address->sa_family != AF_UNIX)
        return 0;
    const struct sockaddr_un* un  = (const struct sockaddr_un*)address;
    const size_t              max = length - offsetof(struct sockaddr_un, sun_path);
    if (max == 0)
        return 0;
    if (un->sun_path[0] == 0) {
        const char*  name     = un->sun_path + 1;
        const size_t name_len = max - 1;
        size_t       n        = 0;
        while (n < name_len && name[n] != 0)
            ++n;
        if (n == 0)
            return 0;
        if (is_x11_abstract(name, n))
            return TD_EBPF_FAMILY_X11;
        if (is_wayland_abstract(name, n))
            return TD_EBPF_FAMILY_WAYLAND;
        return 0;
    }
    char         path[108];
    const size_t n = strnlen(un->sun_path, max < sizeof(path) - 1 ? max : sizeof(path) - 1);
    memcpy(path, un->sun_path, n);
    path[n] = 0;
    if (is_wayland_path(path))
        return TD_EBPF_FAMILY_WAYLAND;
    if (is_x11_path(path))
        return TD_EBPF_FAMILY_X11;
    return 0;
}

static int request_keymap(int sock, uint32_t* base, uint32_t* count, uint32_t* policy_generation, uint32_t* keymap_object_id, uint32_t* object_ids, size_t max_ids, size_t* object_count, uint64_t inode, uint32_t hash, int budget_ms) {
    const uint64_t deadline = monotonic_ms() + (uint64_t)budget_ms;
    for (;;) {
        const uint64_t now = monotonic_ms();
        if (now >= deadline)
            return -1;
        const int     remaining = (int)(deadline - now);
        struct pollfd ready     = {.fd = sock, .events = POLLIN, .revents = 0};
        const int     pr        = poll(&ready, 1, remaining);
        if (pr < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (pr == 0)
            return -1;
        struct td_ebpf_fd_message reply;
        struct iovec                 iov = {.iov_base = &reply, .iov_len = sizeof(reply)};
        char                         control[CMSG_SPACE(sizeof(int) * 4)];
        struct msghdr                message;
        memset(&message, 0, sizeof(message));
        message.msg_iov        = &iov;
        message.msg_iovlen     = 1;
        message.msg_control    = control;
        message.msg_controllen = sizeof(control);
        const ssize_t received = (ssize_t)syscall(SYS_recvmsg, sock, &message, MSG_CMSG_CLOEXEC | MSG_DONTWAIT);
        if (received < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
                continue;
            return -1;
        }
        int fds[4];
        int fd_count = 0;
        for (struct cmsghdr* cmsg = CMSG_FIRSTHDR(&message); cmsg != NULL; cmsg = CMSG_NXTHDR(&message, cmsg)) {
            if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS)
                continue;
            const size_t n = (cmsg->cmsg_len - CMSG_LEN(0)) / sizeof(int);
            const int*   p = (const int*)CMSG_DATA(cmsg);
            for (size_t i = 0; i < n && fd_count < 4; ++i)
                fds[fd_count++] = p[i];
        }
        if (received == (ssize_t)sizeof(reply) && reply.version == TD_EBPF_FD_VERSION && reply.family == TD_EBPF_FAMILY_ACK) {
            for (int i = 0; i < fd_count; ++i)
                close(fds[i]);
            continue;
        }
        const int valid = received == (ssize_t)sizeof(reply) && reply.version == TD_EBPF_FD_VERSION && reply.family == TD_EBPF_FAMILY_KEYMAP && reply.inode == inode &&
            reply.reserved == hash && reply.count != 0U &&
            (reply.keymap_object_count != 0U || reply.keymap_object_id != 0U) && reply.keymap_object_count <= 8U &&
            fd_count == 1 && fds[0] >= 0 && (message.msg_flags & MSG_CTRUNC) == 0;
        if (!valid) {
            for (int i = 0; i < fd_count; ++i)
                close(fds[i]);
            return -1;
        }
        struct stat extended;
        if (fstat(fds[0], &extended) != 0 || extended.st_size <= 0 || extended.st_size > TD_KEYMAP_LIMIT) {
            close(fds[0]);
            return -1;
        }
        char magic[16];
        if (pread(fds[0], magic, sizeof(magic), 0) != (ssize_t)sizeof(magic) || memcmp(magic, "xkb_keymap", 10) != 0) {
            close(fds[0]);
            return -1;
        }
        *base              = reply.base;
        *count             = reply.count;
        *policy_generation = reply.policy_generation;
        *keymap_object_id  = reply.keymap_object_id;
        size_t n = reply.keymap_object_count != 0U ? reply.keymap_object_count : 1U;
        if (n > 8U)
            n = 8U;
        if (n > max_ids)
            n = max_ids;
        for (size_t i = 0; i < n; ++i)
            object_ids[i] = reply.keymap_object_count != 0U ? reply.keymap_object_ids[i] : reply.keymap_object_id;
        *object_count = n;
        return fds[0];
    }
}

static int is_nonblocking(int fd, int flags) {
    if ((flags & MSG_DONTWAIT) != 0)
        return 1;
    const int fl = fcntl(fd, F_GETFL, 0);
    return fl >= 0 && (fl & O_NONBLOCK) != 0;
}

static size_t iov_stream_read(const struct msghdr* msg, size_t total, size_t offset, unsigned char* out, size_t length) {
    size_t copied = 0;
    size_t pos    = 0;
    for (size_t i = 0; i < msg->msg_iovlen && copied < length && pos < total; ++i) {
        const struct iovec* iov = &msg->msg_iov[i];
        if (iov->iov_base == NULL || iov->iov_len == 0)
            continue;
        size_t avail = iov->iov_len;
        if (avail > total - pos)
            avail = total - pos;
        const size_t end = pos + avail;
        if (offset < end && offset + (length - copied) > pos) {
            size_t start = offset > pos ? offset - pos : 0;
            size_t take  = avail - start;
            if (take > length - copied)
                take = length - copied;
            memcpy(out + copied, (const unsigned char*)iov->iov_base + start, take);
            copied += take;
            offset += take;
        }
        pos = end;
    }
    return copied;
}

static size_t iov_stream_write(const struct msghdr* msg, size_t total, size_t offset, const unsigned char* in, size_t length) {
    size_t copied = 0;
    size_t pos    = 0;
    for (size_t i = 0; i < msg->msg_iovlen && copied < length && pos < total; ++i) {
        const struct iovec* iov = &msg->msg_iov[i];
        if (iov->iov_base == NULL || iov->iov_len == 0)
            continue;
        size_t avail = iov->iov_len;
        if (avail > total - pos)
            avail = total - pos;
        const size_t end = pos + avail;
        if (offset < end && offset + (length - copied) > pos) {
            size_t start = offset > pos ? offset - pos : 0;
            size_t take  = avail - start;
            if (take > length - copied)
                take = length - copied;
            memcpy((unsigned char*)iov->iov_base + start, in + copied, take);
            copied += take;
            offset += take;
        }
        pos = end;
    }
    return copied;
}

static void maybe_extend_keymap(int fd, struct msghdr* msg, ssize_t received, uint64_t socket_inode_value, int nonblocking, uint32_t wire_start_remaining,
                                uint32_t wire_start_header_len, const unsigned char* start_header) {
    struct stat status;
    if (fstat(fd, &status) != 0 || status.st_size <= 0 || (uint64_t)status.st_size > TD_KEYMAP_LIMIT) {
        return;
    }
    const size_t size = (size_t)status.st_size;
    if (size < 16) {
        return;
    }
    char magic[16];
    if (pread(fd, magic, sizeof(magic), 0) != (ssize_t)sizeof(magic) || memcmp(magic, "xkb_keymap", 10) != 0) {
        return;
    }
    char* text = (char*)malloc(size + 1);
    if (text == NULL)
        return;
    const ssize_t got = pread(fd, text, size, 0);
    if (got != (ssize_t)size) {
        free(text);
        return;
    }
    size_t trimmed_size = size;
    while (trimmed_size > 0 && text[trimmed_size - 1] == '\0')
        --trimmed_size;
    const int      already_extended = memmem(text, trimmed_size, "trongdong-ebpf-unicode base=", sizeof("trongdong-ebpf-unicode base=") - 1) != NULL;
    const uint32_t hash             = td_shim_keymap_hash(text, trimmed_size);
    free(text);
    if (already_extended) {
        return;
    }

    int            memory            = -1;
    uint32_t       base              = 0;
    uint32_t       count             = 0;
    uint32_t       policy_generation = 0;
    uint32_t       object_ids[8]     = {0};
    size_t         object_count      = 0;
    uint32_t       new_size          = 0;
    int            event_positions[8];
    int            event_count       = 0;
    const size_t   total             = (size_t)received;

    /* The daemon sends the extended keymap memfd over the notification
     * socket.  Prefer that reply; the prebuilt shm cache is only the fallback
     * when the socket reply cannot arrive before the keymap event (for
     * example a nonblocking Wayland receive or a tardy daemon reply). */
    int      socket_tried    = 0;
    uint32_t selected_variant = 0xFFU;
    for (int lookup_attempt = 0; lookup_attempt < 8; ++lookup_attempt) {
        int      expected_busy = 0;
        int      used_cache    = 0;
        uint32_t cache_mode    = 0;
        uint32_t app_mode      = 0;
        uint32_t app_layout    = 0;
        uint32_t app_variant   = 0;
        const int have_app     = td_shim_read_app_config(socket_inode_value, &app_mode, &app_layout, &app_variant);
        memory            = -1;
        base              = 0;
        count             = 0;
        policy_generation = 0;
        memset(object_ids, 0, sizeof(object_ids));
        object_count      = 0;
        new_size          = 0;
        memset(event_positions, 0, sizeof(event_positions));
        event_count       = 0;

        if (!atomic_compare_exchange_strong_explicit(&keymap_exchange_busy, &expected_busy, 1, memory_order_acq_rel, memory_order_acquire))
            return;
        if (!nonblocking && !socket_tried) {
            socket_tried = 1;
            uint32_t       keymap_object_id = 0;
            uint32_t       req_object_ids[8] = {0};
            size_t         req_object_count = 0;
            const uint64_t deadline         = monotonic_ms() + TD_KEYMAP_BUDGET_MS;
            for (int attempt = 0; attempt < 2 && memory < 0; ++attempt) {
                const uint64_t now = monotonic_ms();
                if (now >= deadline)
                    break;
                if (!notify_try_lock())
                    break;
                if (send_message_locked(TD_EBPF_FAMILY_KEYMAP, socket_inode_value, 0, 0, hash, 0, fd, 0) < 0) {
                    notify_unlock();
                    continue;
                }
                memory = request_keymap(notify_fd, &base, &count, &policy_generation, &keymap_object_id,
                                        req_object_ids, 8, &req_object_count, socket_inode_value, hash, (int)(deadline - now));
                if (memory < 0)
                    notify_close_locked();
                notify_unlock();
            }
            if (memory >= 0 && req_object_count > 0U) {
                object_count = req_object_count < 8U ? req_object_count : 8U;
                for (size_t i = 0; i < object_count; ++i)
                    object_ids[i] = req_object_ids[i];
            } else if (memory >= 0) {
                close(memory);
                memory = -1;
            }
        }
        if (memory < 0 || object_count == 0U) {
            int cache_ok = td_shim_read_keymap_cache(&memory, &base, &count, &policy_generation, &cache_mode, object_ids, 8, &object_count, hash, (uint32_t)trimmed_size, socket_inode_value, have_app ? (int)app_variant : -1);
            for (int retry = 0; retry < 32 && (!cache_ok || object_count == 0U); ++retry) {
                if (memory >= 0) {
                    close(memory);
                    memory = -1;
                }
                struct timespec delay = {.tv_sec = 0, .tv_nsec = 100000L};
                nanosleep(&delay, NULL);
                cache_ok = td_shim_read_keymap_cache(&memory, &base, &count, &policy_generation, &cache_mode, object_ids, 8, &object_count, hash, (uint32_t)trimmed_size, socket_inode_value, have_app ? (int)app_variant : -1);
            }
            if (object_count == 0U && memory >= 0) {
                close(memory);
                memory = -1;
            }
            if (!cache_ok || object_count == 0U) {
                atomic_store_explicit(&keymap_exchange_busy, 0, memory_order_release);
                return;
            }
            used_cache = 1;
            selected_variant = cache_mode;
        }
        atomic_store_explicit(&keymap_exchange_busy, 0, memory_order_release);
        if (memory < 0 || object_count == 0U) {
            if (memory >= 0)
                close(memory);
            return;
        }

        struct stat extended;
        if (fstat(memory, &extended) != 0 || extended.st_size <= 0 || extended.st_size > TD_KEYMAP_LIMIT) {
            close(memory);
            return;
        }
        new_size = (uint32_t)extended.st_size;
        char new_magic[16];
        if (pread(memory, new_magic, sizeof(new_magic), 0) != (ssize_t)sizeof(new_magic) || memcmp(new_magic, "xkb_keymap", 10) != 0) {
            close(memory);
            return;
        }

    if (msg->msg_iov != NULL && total > 0U && wire_start_header_len != 0xFFU) {
        size_t offset = wire_start_remaining;
        if (wire_start_header_len > 0U && wire_start_header_len < 8U) {
            const size_t  need = 8U - wire_start_header_len;
            unsigned char header[8];
            memcpy(header, start_header, wire_start_header_len);
            if (total >= need && iov_stream_read(msg, total, 0, header + wire_start_header_len, need) == need) {
                const uint32_t object  = (uint32_t)header[0] | ((uint32_t)header[1] << 8U) | ((uint32_t)header[2] << 16U) | ((uint32_t)header[3] << 24U);
                const uint32_t word    = (uint32_t)header[4] | ((uint32_t)header[5] << 8U) | ((uint32_t)header[6] << 16U) | ((uint32_t)header[7] << 24U);
                const uint32_t msgSize = word >> 16U;
                const uint32_t opcode  = word & 0xffffU;
                if (msgSize >= 8U && msgSize <= 65532U && (msgSize % 4U) == 0U && msgSize >= wire_start_header_len && (size_t)(msgSize - wire_start_header_len) <= total) {
                    if (opcode == 0U && msgSize == 16U) {
                        unsigned char body[8];
                        if (iov_stream_read(msg, total, need, body, sizeof(body)) == sizeof(body)) {
                            const uint32_t format     = (uint32_t)body[0] | ((uint32_t)body[1] << 8U) | ((uint32_t)body[2] << 16U) | ((uint32_t)body[3] << 24U);
                            const uint32_t keymapSize = (uint32_t)body[4] | ((uint32_t)body[5] << 8U) | ((uint32_t)body[6] << 16U) | ((uint32_t)body[7] << 24U);
                            if (format == 1U && keymapSize == (uint32_t)size) {
                                for (size_t i = 0; i < object_count; ++i) {
                                    if (object_ids[i] == object) {
                                        event_positions[0] = -(int)wire_start_header_len;
                                        event_count        = 1;
                                        break;
                                    }
                                }
                            }
                        }
                    }
                    offset = msgSize - wire_start_header_len;
                } else {
                    offset = total;
                }
            } else {
                offset = total;
            }
        }
        while (event_count == 0 && offset + 8U <= total) {
            unsigned char header[8];
            if (iov_stream_read(msg, total, offset, header, sizeof(header)) != sizeof(header))
                break;
            const uint32_t object  = (uint32_t)header[0] | ((uint32_t)header[1] << 8U) | ((uint32_t)header[2] << 16U) | ((uint32_t)header[3] << 24U);
            const uint32_t word    = (uint32_t)header[4] | ((uint32_t)header[5] << 8U) | ((uint32_t)header[6] << 16U) | ((uint32_t)header[7] << 24U);
            const uint32_t msgSize = word >> 16U;
            const uint32_t opcode  = word & 0xffffU;
            if (msgSize < 8U || msgSize > 65532U || (msgSize % 4U) != 0U || offset + msgSize > total)
                break;
            if (opcode == 0U && msgSize == 16U) {
                unsigned char body[8];
                if (iov_stream_read(msg, total, offset + 8U, body, sizeof(body)) == sizeof(body)) {
                    const uint32_t format     = (uint32_t)body[0] | ((uint32_t)body[1] << 8U) | ((uint32_t)body[2] << 16U) | ((uint32_t)body[3] << 24U);
                    const uint32_t keymapSize = (uint32_t)body[4] | ((uint32_t)body[5] << 8U) | ((uint32_t)body[6] << 16U) | ((uint32_t)body[7] << 24U);
                    if (format == 1U && keymapSize == (uint32_t)size) {
                        for (size_t i = 0; i < object_count; ++i) {
                            if (object_ids[i] == object) {
                                event_positions[0] = (int)offset;
                                event_count        = 1;
                                break;
                            }
                        }
                    }
                }
            }
            offset += msgSize;
        }
    }
        if (event_count == 0) {
            close(memory);
            memory = -1;
            if (lookup_attempt + 1 < 8) {
                if (used_cache) {
                    struct timespec delay = {.tv_sec = 0, .tv_nsec = 1000000L};
                    nanosleep(&delay, NULL);
                }
                continue;
            }
            return;
        }
        break;
    }

    int occurrences = 0;
    for (struct cmsghdr* cmsg = CMSG_FIRSTHDR(msg); cmsg != NULL; cmsg = CMSG_NXTHDR(msg, cmsg)) {
        if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS)
            continue;
        const size_t n   = (cmsg->cmsg_len - CMSG_LEN(0)) / sizeof(int);
        const int*   fds = (const int*)CMSG_DATA(cmsg);
        for (size_t i = 0; i < n; ++i)
            if (fds[i] == fd)
                ++occurrences;
    }
    if (occurrences != 1) {
        close(memory);
        return;
    }
    const unsigned char sizeBytes[4] = {
        (unsigned char)(new_size & 0xffU),
        (unsigned char)((new_size >> 8U) & 0xffU),
        (unsigned char)((new_size >> 16U) & 0xffU),
        (unsigned char)((new_size >> 24U) & 0xffU),
    };
    for (int e = 0; e < event_count && e < 8; ++e) {
        const int size_offset = event_positions[e] + 12;
        if (size_offset < 0 || (size_t)size_offset + sizeof(sizeBytes) > total ||
            iov_stream_write(msg, total, (size_t)size_offset, sizeBytes, sizeof(sizeBytes)) != sizeof(sizeBytes)) {
            close(memory);
            return;
        }
    }
    int replaced = 0;
    for (struct cmsghdr* cmsg = CMSG_FIRSTHDR(msg); cmsg != NULL; cmsg = CMSG_NXTHDR(msg, cmsg)) {
        if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS)
            continue;
        const size_t n   = (cmsg->cmsg_len - CMSG_LEN(0)) / sizeof(int);
        int*         fds = (int*)CMSG_DATA(cmsg);
        for (size_t i = 0; i < n; ++i) {
            if (fds[i] != fd)
                continue;
            fds[i]   = memory;
            replaced = 1;
            break;
        }
        if (replaced)
            break;
    }
    if (!replaced) {
        close(memory);
        return;
    }
    close(fd);
    /* Confirm the swap so the daemon only promotes keymapBase_ after the
     * application actually received the extended keymap. */
    (void)send_message(TD_EBPF_FAMILY_KEYMAP, socket_inode_value, base, count, hash, policy_generation, -1, selected_variant);
}

__attribute__((constructor)) static void shim_init(void) {
    resolve_symbols();
    td_shim_compute_active();
    if (!td_shim_active())
        return;
    reset_after_fork();
    /* WAYLAND_SOCKET is a single inherited display descriptor.  This is not
     * a descriptor-table scan: unrelated inherited sockets are never
     * reported. */
    const char* ws = getenv("WAYLAND_SOCKET");
    if (ws == NULL || ws[0] == 0)
        return;
    char*      end   = NULL;
    const long value = strtol(ws, &end, 10);
    if (end == ws || *end != 0 || value < 0 || value > 0x7fffffffL)
        return;
    const int   fd = (int)value;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISSOCK(st.st_mode))
        return;
    int       type = 0;
    socklen_t len  = sizeof(type);
    if (getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &len) != 0 || type != SOCK_STREAM)
        return;
    struct sockaddr_storage peer;
    socklen_t               peer_len = sizeof(peer);
    if (getpeername(fd, (struct sockaddr*)&peer, &peer_len) != 0 || peer.ss_family != AF_UNIX)
        return;
    const int inode = socket_inode(fd);
    if (inode == 0)
        return;
    track_socket(fd, TD_EBPF_FAMILY_WAYLAND);
    if (send_message_ack(TD_EBPF_FAMILY_WAYLAND, (uint64_t)inode, fd) >= 0)
        mark_reported(fd, (uint64_t)inode);
}

__attribute__((visibility("default"))) int connect(int __fd, const struct sockaddr* __addr, socklen_t __len) {
    connect_fn     next   = atomic_load_explicit(&real_connect, memory_order_acquire);
    const uint32_t family = td_shim_active() ? classify(__addr, __len) : 0U;
    if (family != 0) {
        const int saved = errno;
        reset_after_fork();
        const int inode = socket_inode(__fd);
        if (inode != 0)
            (void)send_message_ack(TD_EBPF_FAMILY_TRACK, (uint64_t)inode, __fd);
        errno = saved;
    }
    const int result      = next != NULL ? next(__fd, __addr, __len) : (int)syscall(SYS_connect, __fd, __addr, __len);
    const int saved_errno = errno;
    if (result != 0)
        return result;
    if (family == 0 || !td_shim_active()) {
        errno = saved_errno;
        return result;
    }
    reset_after_fork();
    track_socket(__fd, (int)family);
    const int inode = socket_inode(__fd);
    if (inode != 0 && send_message_ack(family, (uint64_t)inode, __fd) >= 0)
        mark_reported(__fd, (uint64_t)inode);
    errno = saved_errno;
    return result;
}

__attribute__((visibility("default"))) ssize_t recvmsg(int __fd, struct msghdr* __message, int __flags) {
    recvmsg_fn    next        = atomic_load_explicit(&real_recvmsg, memory_order_acquire);
    const ssize_t result      = next != NULL ? next(__fd, __message, __flags) : (ssize_t)syscall(SYS_recvmsg, __fd, __message, __flags);
    const int     saved_errno = errno;
    if (result <= 0 || __message == NULL)
        return result;
    reset_after_fork();
    const uint64_t inode = tracked_inode(__fd);
    if (inode == 0 || !td_shim_active()) {
        errno = saved_errno;
        return result;
    }
    const int family = tracked_family(__fd);
    if (family != 0) {
        check_notify_alive();
        if (!tracked_reported(__fd)) {
            if (send_message_ack((uint32_t)family, inode, __fd) >= 0)
                mark_reported(__fd, inode);
        }
    }
    uint32_t      wire_start_remaining  = 0;
    uint32_t      wire_start_header_len = 0;
    unsigned char wire_start_header[8]  = {0};
    if ((__flags & MSG_PEEK) == 0)
        wire_advance(__fd, __message, result, &wire_start_remaining, &wire_start_header_len, wire_start_header);
    if (__message->msg_control == NULL || __message->msg_controllen == 0 || (__message->msg_flags & MSG_CTRUNC) != 0 || (__flags & MSG_PEEK) != 0) {
        errno = saved_errno;
        return result;
    }
    const int nonblocking = is_nonblocking(__fd, __flags);
    int       candidates[8];
    int       count = 0;
    for (struct cmsghdr* cmsg = CMSG_FIRSTHDR(__message); cmsg != NULL && count < 8; cmsg = CMSG_NXTHDR(__message, cmsg)) {
        if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS)
            continue;
        const size_t n   = (cmsg->cmsg_len - CMSG_LEN(0)) / sizeof(int);
        const int*   fds = (const int*)CMSG_DATA(cmsg);
        for (size_t i = 0; i < n && count < 8; ++i)
            candidates[count++] = fds[i];
    }
    for (int i = 0; i < count; ++i)
        maybe_extend_keymap(candidates[i], __message, result, inode, nonblocking, wire_start_remaining, wire_start_header_len, wire_start_header);
    errno = saved_errno;
    return result;
}
