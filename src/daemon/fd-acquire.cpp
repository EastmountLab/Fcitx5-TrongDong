/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Privileged fd acquisition without an LD_PRELOAD shim.
 *
 * The daemon is installed with
 *   setcap cap_sys_ptrace,cap_bpf,cap_perfmon,cap_net_admin+ep trongdongd
 * (file caps only: CapInh/CapAmb stay 0, so nothing leaks into children).
 *
 * The child is prepared before BPF init and released after the daemon drops caps:
 *   - no CAP_SYS_PTRACE  -> returns false; the caller runs the unprivileged
 *     path only (the daemon keeps working, just without fd acquisition);
 *   - CAP_SYS_PTRACE     -> fork()s a copy of the daemon.  The copy keeps
 *     only CAP_SYS_PTRACE, dies with main (PR_SET_PDEATHSIG), finds the
 *     display server by itself (connect probe -> SO_PEERCRED), resolves the
 *     process that actually accepts connections (a wrapper such as
 *     kwin_wayland_wrapper hands the listening socket to kwin_wayland),
 *     reports the server pid, installs a base seccomp allowlist, spawns
 *        worker thread  : pidfd_open(server) + pidfd_open(root) -> poll()
 *                         lifecycle -> re-resolve when the compositor
 *                         restarts (the wrapper persists);
 *        scanner thread : pidfd_getfd scan of the server's accepted sockets
 *                         (once at start, then on listener POLLIN); the
 *                         client's own socket is located in the client
 *                         process by the UNIX_DIAG peer inode and verified
 *                         with SO_COOKIE and getpeername();
 *     and hands every new client to main over SCM_RIGHTS as two descriptors:
 *     the client's socket (SOCKHASH injection target) and the compositor's
 *     accepted socket (used to send wl_keyboard.keymap).
 *   main drops CAP_SYS_PTRACE right after fork() and temporarily keeps the BPF
 *   capabilities; it owns the transport, observer, keymap and injection.
 */
#include "fd-acquire.hpp"

#include "ebpf/fd-protocol.h"
#include "fcitx/log.hpp"

#include <array>
#include <dirent.h>
#include <mutex>
#include <sys/eventfd.h>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iterator>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <linux/audit.h>
#include <linux/capability.h>
#include <linux/filter.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <linux/seccomp.h>
#include <linux/sock_diag.h>
#include <linux/unix_diag.h>
#include <poll.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>
#include <system_error>

namespace td {
namespace {

constexpr int kCapSysPtrace = 19;
constexpr int kMaxScanFd = 4096;

constexpr uint32_t kMsgServer = 1U; // server pid + family
constexpr uint32_t kMsgClient = 2U; // acquired client (two fds)
constexpr uint32_t kMsgGone = 3U;   // display server exited
constexpr uint32_t kMsgKeymapRefresh = 4U; // reacquired, same validated scanner path
constexpr uint64_t kRescanKnown = UINT64_C(1) << 32;

struct AcquireMsg {
    uint32_t type = 0;
    int32_t pid = 0;     // kMsgServer: server pid; kMsgClient: client pid
    uint64_t inode = 0;  // kMsgClient: client socket inode
    uint64_t cookie = 0; // kMsgClient: client socket SO_COOKIE
    uint32_t family = 0; // TD_EBPF_FAMILY_*
};

// Syscalls the acquirer threads need (socket, pidfd, threads, memfd).
constexpr int kAllowedSyscalls[] = {
    __NR_read,
    __NR_write,
    __NR_close,
    __NR_fstat,
#ifdef __NR_poll
    __NR_poll,
#endif
    __NR_ppoll,
    __NR_recvfrom,
    __NR_recvmsg,
    __NR_sendto,
    __NR_sendmsg,
    __NR_socket,
    __NR_bind,
    __NR_connect,
    __NR_getsockopt,
    __NR_getsockname,
    __NR_getpeername,
    __NR_pidfd_getfd,
    __NR_bpf,
    __NR_clone,
    __NR_clone3,
    __NR_futex,
    __NR_mmap,
    __NR_munmap,
    __NR_mprotect,
    __NR_mremap,
    __NR_brk,
    __NR_madvise,
    __NR_rt_sigaction,
    __NR_rt_sigprocmask,
    __NR_sigaltstack,
    __NR_set_robust_list,
    __NR_rseq,
    __NR_prctl,
    __NR_sched_getaffinity,
    __NR_sched_yield,
    __NR_gettid,
    __NR_getpid,
    __NR_getppid,
    __NR_getuid,
    __NR_geteuid,
    __NR_tgkill,
    __NR_exit,
    __NR_exit_group,
    __NR_clock_gettime,
    __NR_clock_nanosleep,
    __NR_nanosleep,
    __NR_seccomp,
    __NR_getrandom,
    __NR_rt_sigreturn,
    __NR_membarrier,
    __NR_openat,
    __NR_memfd_create,
    __NR_lseek,
    __NR_pwrite64,
    __NR_ftruncate,
    __NR_ioctl,
    __NR_fcntl,
    __NR_getdents64,
    __NR_dup,
    __NR_dup3,
};

constexpr uint32_t kScAllow = 0x7fff0000U;
constexpr uint32_t kScEperm = 0x00050000U | 1U;

uint64_t readCap(const char* field) {
    FILE* file = std::fopen("/proc/self/status", "r");
    if (file == nullptr)
        return 0;
    char line[256];
    uint64_t value = 0;
    while (std::fgets(line, sizeof(line), file) != nullptr) {
        if (std::strncmp(line, field, std::strlen(field)) == 0) {
            value = std::strtoull(line + std::strlen(field), nullptr, 16);
            break;
        }
    }
    std::fclose(file);
    return value;
}

bool retainPtraceOnly() {
    struct __user_cap_header_struct header{.version = _LINUX_CAPABILITY_VERSION_3, .pid = 0};
    struct __user_cap_data_struct data[2]{};
    data[kCapSysPtrace / 32].effective = data[kCapSysPtrace / 32].permitted =
        1U << (kCapSysPtrace % 32);
    return syscall(SYS_capset, &header, data) == 0;
}

// pinned == 0: pidfd_open allowed without restriction (factory filter).
// pinned != 0: pidfd_open allowed only for args[0] == pinned, per thread.
bool installSeccomp(uint32_t pinned) {
#if defined(__x86_64__) && !defined(__ILP32__)
    constexpr uint32_t auditArch = AUDIT_ARCH_X86_64;
#elif defined(__aarch64__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    constexpr uint32_t auditArch = AUDIT_ARCH_AARCH64;
#elif defined(__riscv) && __riscv_xlen == 64
    constexpr uint32_t auditArch = AUDIT_ARCH_RISCV64;
#else
    constexpr uint32_t auditArch = 0U;
#endif
    if constexpr (auditArch == 0U) {
        errno = ENOTSUP;
        return false;
    }
    std::vector<struct sock_filter> f;
    f.reserve(2 * std::size(kAllowedSyscalls) + 16);
    auto emit = [&](struct sock_filter insn) { f.push_back(insn); };
    emit(BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch)));
    emit(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, auditArch, 1, 0));
    emit(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS));
    emit(BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)));
    for (const int nr : kAllowedSyscalls) {
        emit(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, static_cast<uint32_t>(nr), 0, 1));
        emit(BPF_STMT(BPF_RET | BPF_K, kScAllow));
    }
    if (pinned == 0U) {
        emit(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_pidfd_open, 0, 1));
        emit(BPF_STMT(BPF_RET | BPF_K, kScAllow));
    } else {
        emit(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_pidfd_open, 0, 4));
        emit(BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[0])));
        emit(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, pinned, 1, 0));
        emit(BPF_STMT(BPF_RET | BPF_K, kScEperm));
        emit(BPF_STMT(BPF_RET | BPF_K, kScAllow));
    }
    emit(BPF_STMT(BPF_RET | BPF_K, kScEperm));
    struct sock_fprog prog{.len = static_cast<unsigned short>(f.size()), .filter = f.data()};
    return syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, 0, &prog) == 0;
}

// ---- display socket paths (same rules as wayland-observer.cpp) ----
std::string displayPath() {
    const char* name = std::getenv("WAYLAND_DISPLAY");
    if (name != nullptr && name[0] != '\0') {
        if (name[0] == '/')
            return name;
        const char* runtime = std::getenv("XDG_RUNTIME_DIR");
        if (runtime != nullptr && runtime[0] != '\0')
            return std::string(runtime) + "/" + name;
    }
    const char* display = std::getenv("DISPLAY");
    if (display == nullptr || display[0] == '\0')
        return {};
    const std::string value(display);
    const size_t colon = value.rfind(':');
    if (colon == std::string::npos)
        return {};
    const int n = std::atoi(value.c_str() + colon + 1);
    char buf[64];
    std::snprintf(buf, sizeof(buf), "/tmp/.X11-unix/X%d", n);
    return buf;
}

bool samePath(const struct sockaddr_un& address, const std::string& path) {
    return path.size() < sizeof(address.sun_path) &&
           std::strncmp(address.sun_path, path.c_str(), sizeof(address.sun_path)) == 0;
}

// connect() probe: SO_PEERCRED.pid of the socket owner is the server.
pid_t probeServerPid(const std::string& path) {
    if (path.empty() || path.size() >= sizeof(sockaddr_un::sun_path))
        return 0;
    struct sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::strncpy(address.sun_path, path.c_str(), sizeof(address.sun_path) - 1);
    const int fd = static_cast<int>(socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
    if (fd < 0)
        return 0;
    if (connect(fd, reinterpret_cast<const struct sockaddr*>(&address), sizeof(address)) != 0) {
        close(fd);
        return 0;
    }
    struct ucred cred{};
    socklen_t length = sizeof(cred);
    const int ok = getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &length);
    close(fd);
    return ok == 0 && length == sizeof(cred) && cred.pid > 0 ? cred.pid : 0;
}

// ---- UNIX_DIAG: find an AF_UNIX socket entry by cookie or inode ----
struct DiagHit {
    bool found = false;
    uint32_t ino = 0;
    uint32_t peer = 0;
    uint64_t cookie = 0;
};

DiagHit diagLookup(uint64_t cookie, uint32_t inodeFilter) {
    DiagHit out;
    const int fd =
        static_cast<int>(socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC, NETLINK_SOCK_DIAG));
    if (fd < 0)
        return out;
    struct sockaddr_nl local{};
    local.nl_family = AF_NETLINK;
    (void)bind(fd, reinterpret_cast<struct sockaddr*>(&local), sizeof(local));
    struct {
        struct nlmsghdr h;
        struct unix_diag_req r;
    } req{};
    req.h.nlmsg_len = sizeof(req);
    req.h.nlmsg_type = SOCK_DIAG_BY_FAMILY;
    req.h.nlmsg_flags = NLM_F_REQUEST | NLM_F_DUMP;
    req.h.nlmsg_seq = 1;
    req.r.sdiag_family = AF_UNIX;
    req.r.udiag_states = 0xffffffffU;
    req.r.udiag_show = UDIAG_SHOW_NAME | UDIAG_SHOW_PEER;
    if (send(fd, &req, sizeof(req), 0) < 0) {
        close(fd);
        return out;
    }
    for (;;) {
        char buf[16384];
        ssize_t n = recv(fd, buf, sizeof(buf), 0);
        if (n <= 0)
            break;
        int done = 0;
        for (struct nlmsghdr* h = reinterpret_cast<struct nlmsghdr*>(buf);
             NLMSG_OK(h, static_cast<unsigned>(n)); h = NLMSG_NEXT(h, n)) {
            if (h->nlmsg_type == NLMSG_DONE) {
                done = 1;
                break;
            }
            if (h->nlmsg_type != SOCK_DIAG_BY_FAMILY)
                continue;
            auto* m = reinterpret_cast<struct unix_diag_msg*>(NLMSG_DATA(h));
            const uint64_t ck =
                (static_cast<uint64_t>(m->udiag_cookie[1]) << 32U) | m->udiag_cookie[0];
            const bool match = (cookie != 0U && ck == cookie) ||
                               (inodeFilter != 0U && m->udiag_ino == inodeFilter);
            if (!match)
                continue;
            uint32_t peer = 0;
            auto* rta = reinterpret_cast<struct rtattr*>(reinterpret_cast<char*>(m) +
                                                         NLMSG_ALIGN(sizeof(*m)));
            int len = static_cast<int>(h->nlmsg_len - NLMSG_LENGTH(sizeof(*m)));
            for (; RTA_OK(rta, len); rta = RTA_NEXT(rta, len))
                if (rta->rta_type == UNIX_DIAG_PEER)
                    std::memcpy(&peer, RTA_DATA(rta), sizeof(peer));
            out.found = true;
            out.ino = m->udiag_ino;
            out.peer = peer;
            out.cookie = ck;
            break;
        }
        if (done || (out.found && inodeFilter != 0U))
            break;
    }
    close(fd);
    return out;
}

// ---- main <-> acquirer IPC ----
int sendMsg(int sock, const AcquireMsg& m) {
    return static_cast<int>(send(sock, &m, sizeof(m), MSG_NOSIGNAL));
}

int sendMsgFd(int sock, const AcquireMsg& m, int fd1, int fd2) {
    struct iovec iov{.iov_base = const_cast<AcquireMsg*>(&m), .iov_len = sizeof(m)};
    struct msghdr header{};
    header.msg_iov = &iov;
    header.msg_iovlen = 1;
    std::array<char, CMSG_SPACE(sizeof(int) * 2)> control{};
    header.msg_control = control.data();
    header.msg_controllen = control.size();
    struct cmsghdr* cmsg = CMSG_FIRSTHDR(&header);
    if (cmsg == nullptr)
        return -1;
    const int fds[2] = {fd1, fd2};
    cmsg->cmsg_level = SOL_SOCKET;
    cmsg->cmsg_type = SCM_RIGHTS;
    cmsg->cmsg_len = CMSG_LEN(sizeof(fds));
    std::memcpy(CMSG_DATA(cmsg), fds, sizeof(fds));
    return static_cast<int>(sendmsg(sock, &header, MSG_NOSIGNAL));
}

int recvMsg(int sock, AcquireMsg& m, int& fd1, int& fd2) {
    struct iovec iov{.iov_base = &m, .iov_len = sizeof(m)};
    struct msghdr header{};
    header.msg_iov = &iov;
    header.msg_iovlen = 1;
    std::array<char, CMSG_SPACE(sizeof(int) * 2)> control{};
    header.msg_control = control.data();
    header.msg_controllen = control.size();
    const int r = static_cast<int>(recvmsg(sock, &header, 0));
    fd1 = -1;
    fd2 = -1;
    for (struct cmsghdr* cmsg = CMSG_FIRSTHDR(&header); cmsg != nullptr;
         cmsg = CMSG_NXTHDR(&header, cmsg)) {
        if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS ||
            cmsg->cmsg_len < CMSG_LEN(0))
            continue;
        const size_t count = (cmsg->cmsg_len - CMSG_LEN(0)) / sizeof(int);
        for (size_t i = 0; i < count; ++i) {
            int fd = -1;
            std::memcpy(&fd, CMSG_DATA(cmsg) + (i * sizeof(int)), sizeof(fd));
            if (fd1 < 0)
                fd1 = fd;
            else if (fd2 < 0)
                fd2 = fd;
            else
                close(fd);
        }
    }
    return r;
}

// ---- acquirer process state ----
struct Acquirer {
    int ipc = -1;
    int scannerWake = -1;
    pid_t rootPid = 0;               // process that created the listening socket
    std::atomic<pid_t> serverPid{0}; // process that accepts connections
    uint32_t family = 0;
    std::string path;
    std::atomic<bool> serverGone{false};
};

std::atomic<int> g_helperPid{-1};
std::atomic<pid_t> g_serverPid{0};
std::atomic<uint32_t> g_serverFamily{0};
std::atomic<bool> g_running{false};
std::thread g_reader;
int g_preparedIpc = -1;
std::mutex g_scannerWakeMutex;
int g_scannerWakeFd = -1;

void notify(int fd, uint64_t signal = 1) {
    if (fd < 0)
        return;
    while (write(fd, &signal, sizeof(signal)) < 0 && errno == EINTR) {}
}
std::function<void(AcquiredClient&&)> g_onClient;

int findListener(int serverFd, const std::string& path);

void collectChildren(pid_t pid, std::vector<pid_t>& out) {
    char taskDir[64];
    std::snprintf(taskDir, sizeof(taskDir), "/proc/%d/task", pid);
    DIR* dir = opendir(taskDir);
    if (dir == nullptr)
        return;
    while (struct dirent* entry = readdir(dir)) {
        if (entry->d_name[0] < '0' || entry->d_name[0] > '9')
            continue;
        char path[320];
        std::snprintf(path, sizeof(path), "/proc/%d/task/%s/children", pid, entry->d_name);
        FILE* file = std::fopen(path, "r");
        if (file == nullptr)
            continue;
        int child = 0;
        while (std::fscanf(file, "%d", &child) == 1)
            if (child > 0)
                out.push_back(static_cast<pid_t>(child));
        std::fclose(file);
    }
    closedir(dir);
}

bool holdsListener(pid_t pid, const std::string& path) {
    const int pfd = static_cast<int>(syscall(SYS_pidfd_open, pid, 0));
    if (pfd < 0)
        return false;
    const int listener = findListener(pfd, path);
    if (listener >= 0)
        close(listener);
    close(pfd);
    return listener >= 0;
}

// Accepted sockets (SO_ACCEPTCONN == 0) bound to `path` held by `pid`.
int countAcceptedSockets(pid_t pid, const std::string& path, pid_t selfPid) {
    const int pfd = static_cast<int>(syscall(SYS_pidfd_open, pid, 0));
    if (pfd < 0)
        return 0;
    int count = 0;
    for (int fd = 0; fd < kMaxScanFd; ++fd) {
        const int g = static_cast<int>(syscall(SYS_pidfd_getfd, pfd, fd, 0));
        if (g < 0)
            continue;
        int accepting = 0;
        socklen_t acceptingLen = sizeof(accepting);
        struct sockaddr_un sa{};
        socklen_t saLen = sizeof(sa);
        struct ucred peer{};
        socklen_t peerLen = sizeof(peer);
        if (getsockopt(g, SOL_SOCKET, SO_ACCEPTCONN, &accepting, &acceptingLen) == 0 &&
            accepting == 0 && getsockname(g, reinterpret_cast<struct sockaddr*>(&sa), &saLen) == 0 &&
            saLen > sizeof(sa.sun_family) && samePath(sa, path) &&
            getsockopt(g, SOL_SOCKET, SO_PEERCRED, &peer, &peerLen) == 0 &&
            peerLen == sizeof(peer) && peer.pid > 0 && peer.pid != selfPid)
            ++count;
        close(g);
    }
    close(pfd);
    return count;
}

// The connect probe reports the pid that created the listening socket.  A
// wrapper can hand that socket to the real compositor (kwin_wayland_wrapper
// passes --wayland-fd to kwin_wayland), so the accepted sockets live in a
// descendant.  Descendants can also inherit the listening socket itself
// (fcitx5 and the daemon are children of the compositor), so the process
// that actually accepts connections is the one holding the most accepted
// sockets bound to `path`.
pid_t resolveAccepterPid(pid_t rootPid, const std::string& path) {
    const pid_t        self = getpid();
    const pid_t        parent = getppid();
    std::vector<pid_t> queue{rootPid};
    std::set<pid_t>    visited;
    pid_t              best = 0;
    int                bestAccepted = 0;
    pid_t              firstChild = 0;
    for (size_t i = 0; i < queue.size() && i < 64; ++i) {
        const pid_t pid = queue[i];
        if (!visited.insert(pid).second)
            continue;
        if (i == 1)
            firstChild = pid;
        if (pid != self && pid != parent) {
            const int accepted = countAcceptedSockets(pid, path, self);
            if (accepted > bestAccepted) {
                bestAccepted = accepted;
                best = pid;
            }
        }
        collectChildren(pid, queue);
    }
    if (best != 0)
        return best;
    // No accepted sockets yet: prefer a direct child holding the listener
    // (the wrapper hands the socket to the compositor), else the probe pid.
    if (firstChild != 0 && holdsListener(firstChild, path))
        return firstChild;
    return rootPid;
}

void acquirerWorker(Acquirer* a) {
    for (;;) {
        const pid_t server = resolveAccepterPid(a->rootPid, a->path);
        if (server <= 0) {
            a->serverGone.store(true, std::memory_order_release);
            notify(a->scannerWake);
            return;
        }
        const int pfd = static_cast<int>(syscall(SYS_pidfd_open, server, 0));
        const int rootFd = static_cast<int>(syscall(SYS_pidfd_open, a->rootPid, 0));
        if (pfd < 0 || rootFd < 0) {
            const int error = errno;
            if (pfd >= 0)
                close(pfd);
            if (rootFd >= 0)
                close(rootFd);
            if (error == ESRCH) {
                // The compositor restarted between resolve and open; retry
                // unless the process that created the socket is gone too.
                if (kill(a->rootPid, 0) != 0 && errno == ESRCH)
                    break;
                struct timespec pause{.tv_sec = 0, .tv_nsec = 50000000L};
                nanosleep(&pause, nullptr);
                continue;
            }
            TD_WARN("fd-acquire: pidfd_open(server) failed: " + std::string(std::strerror(error)));
            a->serverGone.store(true, std::memory_order_release);
            notify(a->scannerWake);
            return;
        }
        if (a->serverPid.load(std::memory_order_acquire) != server) {
            a->serverPid.store(server, std::memory_order_release);
            notify(a->scannerWake);
            AcquireMsg m{};
            m.type = kMsgServer;
            m.pid = server;
            m.family = a->family;
            (void)sendMsg(a->ipc, m);
            TD_INFO("fd-acquire: server pid=" + std::to_string(server));
        }
        struct pollfd pfds[2]{};
        pfds[0] = {.fd = pfd, .events = POLLIN, .revents = 0};
        pfds[1] = {.fd = rootFd, .events = POLLIN, .revents = 0};
        int rc = 0;
        do {
            rc = poll(pfds, 2, -1);
        } while (rc < 0 && errno == EINTR);
        const bool rootGone = (pfds[1].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) != 0;
        close(pfd);
        close(rootFd);
        if (rootGone)
            break;
        // The compositor exited; the wrapper may respawn it.
        TD_INFO("fd-acquire: compositor pid=" + std::to_string(server) + " exited; re-resolving");
        struct timespec pause{.tv_sec = 0, .tv_nsec = 100000000L};
        nanosleep(&pause, nullptr);
    }
    AcquireMsg m{};
    m.type = kMsgGone;
    m.pid = a->serverPid.load(std::memory_order_acquire);
    (void)sendMsg(a->ipc, m);
    a->serverGone.store(true, std::memory_order_release);
    notify(a->scannerWake);
}

// The compositor's listening socket, so the scanner wakes on accept().
int findListener(int serverFd, const std::string& path) {
    for (int fd = 0; fd < kMaxScanFd; ++fd) {
        const int g = static_cast<int>(syscall(SYS_pidfd_getfd, serverFd, fd, 0));
        if (g < 0)
            continue;
        int accepting = 0;
        socklen_t acceptingLen = sizeof(accepting);
        struct sockaddr_un sa{};
        socklen_t saLen = sizeof(sa);
        const bool match =
            getsockopt(g, SOL_SOCKET, SO_ACCEPTCONN, &accepting, &acceptingLen) == 0 &&
            accepting != 0 &&
            getsockname(g, reinterpret_cast<struct sockaddr*>(&sa), &saLen) == 0 &&
            saLen > sizeof(sa.sun_family) && samePath(sa, path);
        if (match)
            return g;
        close(g);
    }
    return -1;
}

// The client's own socket (the SOCKHASH target) lives in the client
// process: find it by the UNIX_DIAG peer inode and verify the cookie
// and the peer address.
int findClientSocket(pid_t clientPid, uint64_t clientIno, uint64_t expectedCookie,
                     const std::string& path) {
    const int pfd = static_cast<int>(syscall(SYS_pidfd_open, clientPid, 0));
    if (pfd < 0)
        return -1;
    int found = -1;
    for (int fd = 0; fd < kMaxScanFd && found < 0; ++fd) {
        const int g = static_cast<int>(syscall(SYS_pidfd_getfd, pfd, fd, 0));
        if (g < 0)
            continue;
        struct stat status{};
        if (fstat(g, &status) != 0 || !S_ISSOCK(status.st_mode) ||
            static_cast<uint64_t>(status.st_ino) != clientIno) {
            close(g);
            continue;
        }
        int type = 0;
        socklen_t typeLen = sizeof(type);
        int accepting = 0;
        socklen_t acceptingLen = sizeof(accepting);
        uint64_t cookie = 0;
        socklen_t cookieLen = sizeof(cookie);
        struct sockaddr_un sa{};
        socklen_t saLen = sizeof(sa);
        const bool ok =
            getsockopt(g, SOL_SOCKET, SO_TYPE, &type, &typeLen) == 0 && type == SOCK_STREAM &&
            getsockopt(g, SOL_SOCKET, SO_ACCEPTCONN, &accepting, &acceptingLen) == 0 &&
            accepting == 0 && getsockopt(g, SOL_SOCKET, SO_COOKIE, &cookie, &cookieLen) == 0 &&
            cookieLen == sizeof(cookie) && (expectedCookie == 0U || cookie == expectedCookie) &&
            getpeername(g, reinterpret_cast<struct sockaddr*>(&sa), &saLen) == 0 &&
            saLen > sizeof(sa.sun_family) && samePath(sa, path);
        if (ok)
            found = g;
        else
            close(g);
    }
    close(pfd);
    return found;
}

bool handleAccepted(Acquirer* a, int acceptedFd, uint64_t acceptedIno, pid_t clientPid, bool refresh) {
    const DiagHit accepted = diagLookup(0, static_cast<uint32_t>(acceptedIno));
    if (!accepted.found || accepted.peer == 0U)
        return false;
    const uint64_t clientIno = accepted.peer;
    const DiagHit clientDiag = diagLookup(0, static_cast<uint32_t>(clientIno));
    if (!clientDiag.found || (refresh && clientDiag.peer != acceptedIno))
        return false;
    const int clientFd = findClientSocket(clientPid, clientIno, clientDiag.cookie, a->path);
    if (clientFd < 0) {
        TD_DEBUG("fd-acquire: client socket not found pid=" + std::to_string(clientPid) +
                 " ino=" + std::to_string(clientIno));
        return false;
    }
    AcquireMsg m{};
    m.type = refresh ? kMsgKeymapRefresh : kMsgClient;
    m.pid = clientPid;
    m.inode = clientIno;
    m.cookie = clientDiag.cookie;
    m.family = a->family;
    const int rc = sendMsgFd(a->ipc, m, clientFd, acceptedFd);
    close(clientFd);
    if (rc < 0) {
        TD_WARN("fd-acquire: send client failed: " + std::string(std::strerror(errno)));
        return false;
    }
    TD_INFO("fd-acquire: acquired client pid=" + std::to_string(clientPid) +
            " ino=" + std::to_string(clientIno) + " accepted=" + std::to_string(acceptedIno));
    return true;
}

void scanServerFds(Acquirer* a, int serverFd, std::set<uint64_t>& seen, bool refresh = false) {
    std::set<uint64_t> current;
    for (int fd = 0; fd < kMaxScanFd; ++fd) {
        const int g = static_cast<int>(syscall(SYS_pidfd_getfd, serverFd, fd, 0));
        if (g < 0)
            continue;
        struct stat status{};
        int accepting = 0;
        socklen_t acceptingLen = sizeof(accepting);
        struct sockaddr_un sa{};
        socklen_t saLen = sizeof(sa);
        struct ucred peer{};
        socklen_t peerLen = sizeof(peer);
        uint64_t cookie = 0;
        socklen_t cookieLen = sizeof(cookie);
        const bool ok = fstat(g, &status) == 0 && S_ISSOCK(status.st_mode) &&
                        getsockopt(g, SOL_SOCKET, SO_ACCEPTCONN, &accepting, &acceptingLen) == 0 &&
                        accepting == 0 &&
                        getsockname(g, reinterpret_cast<struct sockaddr*>(&sa), &saLen) == 0 &&
                        saLen > sizeof(sa.sun_family) && samePath(sa, a->path) &&
                        getsockopt(g, SOL_SOCKET, SO_PEERCRED, &peer, &peerLen) == 0 &&
                        peerLen == sizeof(peer) && peer.pid > 0 &&
                        peer.pid != a->serverPid.load(std::memory_order_acquire) &&
                        getsockopt(g, SOL_SOCKET, SO_COOKIE, &cookie, &cookieLen) == 0 &&
                        cookieLen == sizeof(cookie) && cookie != 0U;
        if (!ok) {
            close(g);
            continue;
        }
        const uint64_t acceptedIno = static_cast<uint64_t>(status.st_ino);
        current.insert(acceptedIno);
        const bool known = seen.contains(acceptedIno);
        const bool refreshKnown = known && refresh && a->family == TD_EBPF_FAMILY_WAYLAND;
        if ((!known || refreshKnown) && handleAccepted(a, g, acceptedIno, peer.pid, refreshKnown))
            seen.insert(acceptedIno);
        close(g);
    }
    for (auto it = seen.begin(); it != seen.end();) {
        if (!current.contains(*it))
            it = seen.erase(it);
        else
            ++it;
    }
}

uint64_t steadyMs() {
    struct timespec ts{};
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return static_cast<uint64_t>(ts.tv_sec) * 1000U + static_cast<uint64_t>(ts.tv_nsec) / 1000000U;
}

void acquirerScanner(Acquirer* a) {
    std::set<uint64_t> seen;
    while (!a->serverGone.load(std::memory_order_acquire)) {
        const pid_t pid = a->serverPid.load(std::memory_order_acquire);
        if (pid <= 0) {
            struct timespec pause{.tv_sec = 0, .tv_nsec = 10000000L};
            nanosleep(&pause, nullptr);
            continue;
        }
        const int serverFd = static_cast<int>(syscall(SYS_pidfd_open, pid, 0));
        if (serverFd < 0) {
            struct timespec pause{.tv_sec = 0, .tv_nsec = 10000000L};
            nanosleep(&pause, nullptr);
            continue;
        }
        const int listener = findListener(serverFd, a->path);
        seen.clear();
        // Scan once: clients that connected before the daemon started.
        scanServerFds(a, serverFd, seen);
        // A connection makes the listener readable, but the compositor may
        // accept() it only after our scan: the accepted socket then appears
        // in its fd table with no further POLLIN.  Keep scanning briefly
        // after each wakeup so that connection is not missed.
        uint64_t rescanUntil = 0;
        while (!a->serverGone.load(std::memory_order_acquire) &&
               a->serverPid.load(std::memory_order_acquire) == pid) {
            struct pollfd pfds[3]{};
            pfds[0] = {.fd = serverFd, .events = POLLIN, .revents = 0};
            pfds[1] = {.fd = rescanUntil == 0 ? listener : -1, .events = POLLIN, .revents = 0};
            pfds[2] = {.fd = a->scannerWake, .events = POLLIN, .revents = 0};
            int       timeout = listener >= 0 ? -1 : 100;
            if (rescanUntil != 0) {
                const uint64_t now = steadyMs();
                timeout = rescanUntil > now ? static_cast<int>(rescanUntil - now) : 0;
                if (timeout > 10)
                    timeout = 10;
            }
            const int rc = poll(pfds, 3, timeout);
            if (rc < 0 && errno == EINTR)
                continue;
            if ((pfds[0].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) != 0)
                break; // compositor exited: the worker publishes a new pid
            if ((pfds[2].revents & POLLIN) != 0) {
                uint64_t n = 0;
                while (read(a->scannerWake, &n, sizeof(n)) < 0 && errno == EINTR) {}
                if (a->serverGone.load(std::memory_order_acquire) ||
                    a->serverPid.load(std::memory_order_acquire) != pid)
                    break;
                // Syscall-exit notification: the accepted fd is now in the
                // table. No need to wait for the listener retry tick.
                scanServerFds(a, serverFd, seen, n >= kRescanKnown);
                rescanUntil = 0;
                continue;
            }
            bool scan = false;
            if (listener < 0) {
                scan = true;
            } else if ((pfds[1].revents & POLLIN) != 0) {
                scan        = true;
                rescanUntil = steadyMs() + 100;
            } else if (rescanUntil != 0) {
                if (steadyMs() >= rescanUntil)
                    rescanUntil = 0;
                else
                    scan = true;
            }
            if (scan)
                scanServerFds(a, serverFd, seen);
        }
        if (listener >= 0)
            close(listener);
        close(serverFd);
    }
}

[[noreturn]] void acquirerMain(int ipc, int scannerWake, pid_t wantParent) {
    if (prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) != 0 || getppid() != wantParent)
        _exit(3);
    prctl(PR_SET_DUMPABLE, 0, 0, 0, 0);
    signal(SIGTERM, SIG_DFL);
    signal(SIGINT, SIG_DFL);
    // Drop the daemon's descriptors (addon IPC, BPF maps, ...): the
    // helper keeps only its IPC socket and the scanner wake descriptor.
    for (int fd = 3; fd < 4096; ++fd)
        if (fd != ipc && fd != scannerWake)
            close(fd);
    // Keep only CAP_SYS_PTRACE: the BPF capabilities stay in main.
    if (!retainPtraceOnly())
        _exit(3);

    unsigned char ready = 0;
    ssize_t n;
    do {
        n = recv(ipc, &ready, sizeof(ready), 0);
    } while (n < 0 && errno == EINTR);
    if (n != 1 || ready != 1U)
        _exit(3);
    Acquirer a;
    a.ipc = ipc;
    a.scannerWake = scannerWake;
    a.path = displayPath();
    if (a.path.empty()) {
        TD_WARN("fd-acquire: no display socket in the environment");
        _exit(4);
    }
    a.rootPid = probeServerPid(a.path);
    if (a.rootPid <= 0) {
        TD_WARN("fd-acquire: no display server at " + a.path);
        _exit(4);
    }
    a.family = a.path.starts_with("/tmp/.X11-unix/") ? TD_EBPF_FAMILY_X11 : TD_EBPF_FAMILY_WAYLAND;
    const pid_t accepter = resolveAccepterPid(a.rootPid, a.path);
    a.serverPid.store(accepter > 0 ? accepter : a.rootPid, std::memory_order_release);
    TD_INFO("fd-acquire: display server pid=" + std::to_string(a.serverPid.load()) + " at " + a.path);
    AcquireMsg m{};
    m.type = kMsgServer;
    m.pid = a.serverPid.load();
    m.family = a.family;
    (void)sendMsg(ipc, m);

    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0 || !installSeccomp(0U)) {
        TD_WARN("fd-acquire: base seccomp failed: " + std::string(std::strerror(errno)));
        _exit(5);
    }
    std::thread worker(acquirerWorker, &a);
    std::thread scanner(acquirerScanner, &a);
    scanner.join();
    worker.join();
    _exit(0);
}

} // namespace

bool fdAcquirePrepare() {
    if (g_preparedIpc >= 0)
        return true;
    // The capability is dropped from main after the fork, so a helper that
    // exited cannot be restarted from this process.
    static std::atomic<bool> started{false};
    if (started.load())
        return false;
    static std::atomic<bool> capReported{false};
    if ((readCap("CapEff:\t") & (1ULL << kCapSysPtrace)) == 0) {
        if (!capReported.exchange(true, std::memory_order_acq_rel))
            TD_INFO("fd-acquire: CAP_SYS_PTRACE not in CapEff; fd acquisition disabled");
        return false; // unprivileged path: no fd acquisition
    }
    // A login session can leave inheritable capabilities set (for example
    // CAP_WAKE_ALARM).  The binary's file capabilities carry inheritable=0,
    // so those bits grant nothing; clear inheritable and ambient instead of
    // refusing, so the helper starts with an empty inheritable/ambient set.
    if (prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_CLEAR_ALL, 0L, 0L, 0L) != 0)
        return false;
    {
        struct __user_cap_header_struct header{.version = _LINUX_CAPABILITY_VERSION_3, .pid = 0};
        struct __user_cap_data_struct data[2]{};
        if (syscall(SYS_capget, &header, data) != 0)
            return false;
        data[0].inheritable = 0;
        data[1].inheritable = 0;
        if (syscall(SYS_capset, &header, data) != 0)
            return false;
    }

    int sp[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sp) != 0)
        return false;
    const int scannerWake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (scannerWake < 0) {
        close(sp[0]);
        close(sp[1]);
        return false;
    }
    const pid_t parent = getpid();
    const pid_t child = fork();
    if (child < 0) {
        close(scannerWake);
        close(sp[0]);
        close(sp[1]);
        return false;
    }
    if (child == 0) {
        close(sp[0]);
        acquirerMain(sp[1], scannerWake, parent);
    }
    close(sp[1]);
    g_helperPid.store(child, std::memory_order_release);
    g_preparedIpc = sp[0];
    {
        std::scoped_lock lock(g_scannerWakeMutex);
        g_scannerWakeFd = scannerWake;
    }
    started.store(true, std::memory_order_release);
    return true;
}

int32_t fdAcquireChildPid() { return g_helperPid.load(std::memory_order_acquire); }

bool fdAcquireStart(std::function<void(AcquiredClient&&)> onClient,
                    std::function<void(int32_t)> onServerChanged) {
    const int ipc = std::exchange(g_preparedIpc, -1);
    if (ipc < 0)
        return false;
    const unsigned char ready = 1;
    ssize_t n;
    do {
        n = send(ipc, &ready, sizeof(ready), MSG_NOSIGNAL);
    } while (n < 0 && errno == EINTR);
    if (n != 1) {
        close(ipc);
        fdAcquireStop();
        return false;
    }
    g_onClient = std::move(onClient);
    g_running.store(true, std::memory_order_release);
    try {
        g_reader = std::thread([ipc, onServerChanged = std::move(onServerChanged)] {
            for (;;) {
                AcquireMsg m{};
                int fd1 = -1;
                int fd2 = -1;
                const int r = recvMsg(ipc, m, fd1, fd2);
                if (r <= 0) {
                    if (fd1 >= 0)
                        close(fd1);
                    if (fd2 >= 0)
                        close(fd2);
                    // The helper exited (display server gone or startup failure):
                    // reap it and allow a later restart.
                    const pid_t child = g_helperPid.exchange(-1);
                    if (child > 0)
                        (void)waitpid(child, nullptr, 0);
                    g_running.store(false, std::memory_order_release);
                    g_serverPid.store(0, std::memory_order_release);
                    if (onServerChanged)
                        onServerChanged(0);
                    break;
                }
                if (m.type == kMsgServer) {
                    g_serverPid.store(m.pid, std::memory_order_release);
                    g_serverFamily.store(m.family, std::memory_order_release);
                    if (onServerChanged)
                        onServerChanged(m.pid);
                    TD_INFO("fd-acquire: server pid=" + std::to_string(m.pid));
                } else if (m.type == kMsgClient || m.type == kMsgKeymapRefresh) {
                    AcquiredClient client;
                    client.fd = fd1;
                    client.acceptedFd = fd2;
                    client.inode = m.inode;
                    client.pid = m.pid;
                    client.cookie = m.cookie;
                    client.family = m.family;
                    client.keymapRefresh = m.type == kMsgKeymapRefresh;
                    if (g_onClient) {
                        g_onClient(std::move(client));
                    } else {
                        if (fd1 >= 0)
                            close(fd1);
                        if (fd2 >= 0)
                            close(fd2);
                    }
                } else if (m.type == kMsgGone) {
                    TD_INFO("fd-acquire: display server " + std::to_string(m.pid) + " exited");
                    g_serverPid.store(0, std::memory_order_release);
                    if (onServerChanged)
                        onServerChanged(0);
                    if (fd1 >= 0)
                        close(fd1);
                    if (fd2 >= 0)
                        close(fd2);
                } else {
                    if (fd1 >= 0)
                        close(fd1);
                    if (fd2 >= 0)
                        close(fd2);
                }
            }
            close(ipc);
        });
    } catch (const std::system_error&) {
        close(ipc);
        fdAcquireStop();
        return false;
    }
    return true;
}

void fdAcquireStop() {
    g_running.store(false, std::memory_order_release);
    if (g_preparedIpc >= 0)
        close(std::exchange(g_preparedIpc, -1));
    // Kill the helper first: its death closes the IPC socket and wakes the
    // reader thread.
    const pid_t child = g_helperPid.exchange(-1);
    if (child > 0) {
        kill(child, SIGKILL);
        (void)waitpid(child, nullptr, 0);
    }
    if (g_reader.joinable())
        g_reader.join();
    g_serverPid.store(0, std::memory_order_release);
    g_serverFamily.store(0, std::memory_order_release);
    std::scoped_lock lock(g_scannerWakeMutex);
    if (g_scannerWakeFd >= 0)
        close(std::exchange(g_scannerWakeFd, -1));
}

void fdAcquireNotifyAccept() {
    std::scoped_lock lock(g_scannerWakeMutex);
    notify(g_scannerWakeFd);
}

void fdAcquireRefreshKeymaps() {
    std::scoped_lock lock(g_scannerWakeMutex);
    // This signal carries no PID, inode, FD, or path. It only rescans the
    // same display server and uses the scanner's existing peer validation.
    notify(g_scannerWakeFd, kRescanKnown);
}

int32_t fdAcquireServerPid() { return g_serverPid.load(std::memory_order_acquire); }
uint32_t fdAcquireServerFamily() { return g_serverFamily.load(std::memory_order_acquire); }

} // namespace td
