/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "launcher-auth.hpp"
#include "linux-preflight.hpp"
#include "received-fd.hpp"
#include <array>
#include <cassert>
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>

extern char** environ;

static int verifyLauncher() {
    using td::ipc::trustedFcitxLauncher;
    assert(!trustedFcitxLauncher(getpid(), "fcitx5"));
    assert(!trustedFcitxLauncher(getpid(), "/tmp/not-a-system-launcher"));
    assert(!trustedFcitxLauncher(getpid(), "/usr/bin/fcitx5"));
    // Exercise the identity check on a system-owned executable without
    // launching Fcitx5, the daemon or any privileged backend. Some systems
    // ship coreutils as symlinks under /usr/bin; the guard intentionally
    // rejects symlinked paths, so resolve the fixture to its real path.
    char link[] = "/usr/bin/sleep";
    if (access(link, X_OK) != 0) {
        if (errno == ENOENT) {
            std::fputs("SKIP: launcher fixture /usr/bin/sleep is unavailable\n", stderr);
            return td::test::skip;
        }
        return td::test::unavailable("launching /usr/bin/sleep", errno);
    }
    char binary[PATH_MAX]{};
    if (!realpath(link, binary))
        return td::test::unavailable("resolving /usr/bin/sleep", errno);
    struct stat fixture{};
    if (stat(binary, &fixture) != 0 || !S_ISREG(fixture.st_mode) || fixture.st_uid != 0 ||
        (fixture.st_mode & (S_IWGRP | S_IWOTH))) {
        std::fprintf(stderr, "SKIP: launcher fixture %s is not a root-owned regular file\n",
                     binary);
        return td::test::skip;
    }
    if (const int status = td::test::checkProcExe(); status != 0)
        return status;
    char delay[] = "3";
    char* args[] = {binary, delay, nullptr};
    pid_t child = 0;
    assert(posix_spawn(&child, binary, nullptr, nullptr, args, environ) == 0);
    const bool match = trustedFcitxLauncher(child, binary);
    char otherPath[PATH_MAX]{};
    const char* other = "/usr/bin/true";
    if (realpath(other, otherPath) && std::strcmp(otherPath, binary) != 0)
        other = otherPath;
    const bool mismatch = trustedFcitxLauncher(child, other);
    kill(child, SIGTERM);
    while (waitpid(child, nullptr, 0) < 0 && errno == EINTR) {
    }
    assert(match && !mismatch);
    return 0;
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
    int pair[2]{};
    assert(pipe(pair) == 0);
    const int fd = pair[0];
    assert(close(pair[1]) == 0);
    std::memcpy(CMSG_DATA(cmsg), &fd, sizeof(fd));
    {
        td::ipc::ReceivedFd owned(msg);
        assert(owned.valid() && owned.hasFd());
    }
    errno = 0;
    assert(fcntl(fd, F_GETFD) < 0 && errno == EBADF);
}

int main(int argc, char** argv) {
    if (argc == 2 && std::strcmp(argv[1], "--launcher") == 0)
        return verifyLauncher();
    assert(argc == 1);
    verifyDescriptorOwnership();
}
