/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include "fd-guard.hpp"
#include <cstddef>
#include <cstring>
#include <sys/socket.h>

namespace td::ipc {

// Call after any successful recvmsg, even when its payload is invalid.
// Retain at most one descriptor. Excess descriptors are closed on sight.
class ReceivedFd {
  public:
    explicit ReceivedFd(msghdr& message) {
        for (auto* cmsg = CMSG_FIRSTHDR(&message); cmsg; cmsg = CMSG_NXTHDR(&message, cmsg)) {
            if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS) {
                valid_ = false;
                continue;
            }
            if (cmsg->cmsg_len < CMSG_LEN(0)) {
                valid_ = false;
                continue;
            }
            const size_t bytes = cmsg->cmsg_len - CMSG_LEN(0);
            if (bytes == 0 || bytes % sizeof(int) != 0)
                valid_ = false;
            for (size_t offset = 0; offset + sizeof(int) <= bytes; offset += sizeof(int)) {
                int fd = -1;
                std::memcpy(&fd, CMSG_DATA(cmsg) + offset, sizeof(fd));
                FdGuard received(fd);
                if (fd_.isValid()) {
                    valid_ = false;
                } else {
                    fd_.reset(received.release());
                }
            }
        }
    }

    [[nodiscard]] bool valid() const { return valid_; }
    [[nodiscard]] bool hasFd() const { return fd_.isValid(); }
    [[nodiscard]] int release() { return fd_.release(); }

  private:
    FdGuard fd_;
    bool valid_ = true;
};

inline bool validDatagram(size_t received, size_t expected, int flags) {
    return received == expected && !(flags & (MSG_TRUNC | MSG_CTRUNC));
}

} // namespace td::ipc
