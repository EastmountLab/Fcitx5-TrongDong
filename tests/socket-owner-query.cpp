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
    using td::observer_owners::findOwners;
    using td::observer_owners::Query;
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
    struct stat second{};
    assert(fstat(fds[1], &second) == 0);
    const std::set<pid_t> self{getpid()}, noOwner{};
    const Query queries[]{{info.st_ino, self}, {info.st_ino, noOwner},
                          {second.st_ino, self}, {0, noOwner}};
    assert((findOwners(queries, -1) ==
            std::vector{Match::Expected, Match::Other, Match::Expected, Match::Unseen}));
    assert((findOwners(queries, getpid()) ==
            std::vector{Match::Unseen, Match::Unseen, Match::Unseen, Match::Unseen}));
    assert(close(fds[0]) == 0);
    assert(findOwner(info.st_ino, {getpid()}, -1) != Match::Expected);
    assert(close(fds[1]) == 0);
}
