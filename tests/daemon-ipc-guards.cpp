/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "launcher-auth.hpp"
#include "received-fd.hpp"
#include <array>
#include <cassert>
#include <cerrno>
#include <csignal>
#include <spawn.h>
#include <sys/wait.h>

extern char** environ;

static void verifyLauncher() {
    using td::ipc::trustedFcitxLauncher;
    assert(!trustedFcitxLauncher(getpid(), "fcitx5"));
    assert(!trustedFcitxLauncher(getpid(), "/tmp/not-a-system-launcher"));
    assert(!trustedFcitxLauncher(getpid(), "/usr/bin/fcitx5"));
    // Exercise the identity check on a system-owned executable without
    // launching Fcitx5, the daemon or any privileged backend.
    char binary[] = "/usr/bin/sleep";
    if (access(binary, X_OK) != 0)
        return;
    char delay[] = "3";
    char* args[] = {binary, delay, nullptr};
    pid_t child = 0;
    assert(posix_spawn(&child, binary, nullptr, nullptr, args, environ) == 0);
    const bool match = trustedFcitxLauncher(child, binary);
    const bool mismatch = trustedFcitxLauncher(child, "/usr/bin/true");
    kill(child, SIGTERM);
    while (waitpid(child, nullptr, 0) < 0 && errno == EINTR) {
    }
    assert(match && !mismatch);
}

static void verifyDescriptorOwnership() {
    using td::ipc::validDatagram;
    assert(validDatagram(8, 8, 0));
    assert(!validDatagram(7, 8, 0));
    assert(!validDatagram(8, 8, MSG_TRUNC));
    assert(!validDatagram(8, 8, MSG_CTRUNC));

    // Synthetic ancillary metadata representing a received FD, with no daemon.
    alignas(cmsghdr) std::array<char, CMSG_SPACE(sizeof(int))> storage{};
    msghdr msg{};
    msg.msg_control = storage.data();
    msg.msg_controllen = storage.size();
    auto* cmsg = CMSG_FIRSTHDR(&msg);
    cmsg->cmsg_level = SOL_SOCKET;
    cmsg->cmsg_type = SCM_RIGHTS;
    cmsg->cmsg_len = CMSG_LEN(sizeof(int));
    const int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
    assert(fd >= 0);
    std::memcpy(CMSG_DATA(cmsg), &fd, sizeof(fd));
    {
        td::ipc::ReceivedFd owned(msg);
        assert(owned.valid() && owned.hasFd());
    }
    errno = 0;
    assert(fcntl(fd, F_GETFD) < 0 && errno == EBADF);
}

int main() {
    verifyLauncher();
    verifyDescriptorOwnership();
}
