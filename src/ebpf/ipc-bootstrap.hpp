/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include <cerrno>
#include <cstddef>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

namespace td::ipc {
inline constexpr int childSocket = 3;
inline constexpr int sizeSeals = F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL;

class Fd {
  public:
    explicit Fd(int fd = -1) : fd_(fd) {}
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    ~Fd() { reset(); }
    int get() const { return fd_; }
    int release() {
        const int fd = fd_;
        fd_ = -1;
        return fd;
    }
    void reset() {
        if (fd_ >= 0)
            close(release());
    }

  private:
    int fd_;
};

inline int createRegion(size_t size) {
    Fd fd(memfd_create("trongdong-ipc", MFD_CLOEXEC | MFD_ALLOW_SEALING));
    if (fd.get() < 0 || ftruncate(fd.get(), static_cast<off_t>(size)) < 0 ||
        fcntl(fd.get(), F_ADD_SEALS, sizeSeals) < 0)
        return -1;
    return fd.release();
}

inline bool validRegion(int fd, size_t size) {
    struct stat st{};
    const int seals = fcntl(fd, F_GET_SEALS);
    return seals >= 0 && (seals & sizeSeals) == sizeSeals && fstat(fd, &st) == 0 &&
           S_ISREG(st.st_mode) && st.st_size == static_cast<off_t>(size);
}

inline bool peerDisconnected(int fd) {
    struct pollfd pollFd{.fd = fd, .events = POLLIN, .revents = 0};
    const int rc = poll(&pollFd, 1, 0);
    // After bootstrap, readability signals EOF or a protocol violation.
    return fd < 0 || (rc < 0 && errno != EINTR) || (rc > 0 && pollFd.revents != 0);
}

inline bool sendRegion(int socket, int fd) {
    char tag = 'R';
    struct iovec payload{.iov_base = &tag, .iov_len = 1};
    alignas(struct cmsghdr) char ancillary[CMSG_SPACE(sizeof(int))]{};
    struct msghdr msg{};
    msg.msg_iov = &payload;
    msg.msg_iovlen = 1;
    msg.msg_control = ancillary;
    msg.msg_controllen = sizeof(ancillary);
    auto* cmsg = CMSG_FIRSTHDR(&msg);
    cmsg->cmsg_level = SOL_SOCKET;
    cmsg->cmsg_type = SCM_RIGHTS;
    cmsg->cmsg_len = CMSG_LEN(sizeof(int));
    std::memcpy(CMSG_DATA(cmsg), &fd, sizeof(fd));
    ssize_t n;
    do {
        n = sendmsg(socket, &msg, MSG_NOSIGNAL);
    } while (n < 0 && errno == EINTR);
    return n == 1;
}

inline int receiveRegion(int socket) {
    char tag = 0;
    struct iovec payload{.iov_base = &tag, .iov_len = 1};
    alignas(struct cmsghdr) char ancillary[CMSG_SPACE(sizeof(int))]{};
    struct msghdr msg{};
    msg.msg_iov = &payload;
    msg.msg_iovlen = 1;
    msg.msg_control = ancillary;
    msg.msg_controllen = sizeof(ancillary);
    const ssize_t n = recvmsg(socket, &msg, MSG_CMSG_CLOEXEC | MSG_DONTWAIT);
    if (n < 0)
        return -1;
    int first = -1;
    size_t count = 0;
    for (auto* cmsg = CMSG_FIRSTHDR(&msg); cmsg; cmsg = CMSG_NXTHDR(&msg, cmsg)) {
        if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS ||
            cmsg->cmsg_len < CMSG_LEN(0))
            continue;
        const size_t num = (cmsg->cmsg_len - CMSG_LEN(0)) / sizeof(int);
        for (size_t i = 0; i < num; ++i) {
            int received;
            std::memcpy(&received, CMSG_DATA(cmsg) + i * sizeof(int), sizeof(int));
            if (count++ == 0)
                first = received;
            else
                close(received);
        }
    }
    if (n != 1 || tag != 'R' || count != 1 || (msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC))) {
        Fd discard(first);
        return -1;
    }
    return first;
}
} // namespace td::ipc
