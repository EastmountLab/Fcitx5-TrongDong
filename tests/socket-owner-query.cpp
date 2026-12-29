/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "linux-preflight.hpp"
#include "socket-owner-query.hpp"
#include <cassert>
#include <sys/socket.h>
#include <sys/stat.h>

int main() {
    using td::observer_owners::findOwner;
    using td::observer_owners::Match;
    if (const int status = td::test::checkProcExe(); status != 0)
        return status;
    int fds[2]{};
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, fds) != 0)
        return td::test::unavailable("owner fixture socketpair", errno);
    struct stat info{};
    assert(fstat(fds[0], &info) == 0);
    assert(findOwner(info.st_ino, {getpid()}, -1) == Match::Expected);
    assert(findOwner(info.st_ino, {}, -1) == Match::Other);
    assert(findOwner(info.st_ino, {getpid()}, getpid()) == Match::Unseen);
    assert(close(fds[0]) == 0);
    assert(findOwner(info.st_ino, {getpid()}, -1) != Match::Expected);
    assert(close(fds[1]) == 0);
}
