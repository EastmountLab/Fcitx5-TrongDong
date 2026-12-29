/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include <cerrno>
#include <charconv>
#include <cstdint>
#include <dirent.h>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <unistd.h>

namespace td::observer_owners {

enum class Match { Unavailable, Unseen, Other, Expected };

struct CloseDir {
    void operator()(DIR* dir) const { closedir(dir); }
};
using Directory = std::unique_ptr<DIR, CloseDir>;

inline bool ownsInode(pid_t pid, std::string_view expected) {
    const auto path = "/proc/" + std::to_string(pid) + "/fd";
    const Directory fds(opendir(path.c_str()));
    if (!fds)
        return false;
    const int fd = dirfd(fds.get());
    while (const auto* entry = readdir(fds.get())) {
        if (entry->d_name[0] == '.')
            continue;
        char target[64];
        const auto size = readlinkat(fd, entry->d_name, target, sizeof(target));
        if (size > 0 && static_cast<size_t>(size) == expected.size() &&
            std::string_view(target, static_cast<size_t>(size)) == expected)
            return true;
    }
    return false;
}

// Like a complete owner-table census followed by a lookup, except it
// compares only the requested inode and can stop at a known owner.
inline Match findOwner(uint64_t inode, const std::set<pid_t>& expectedPids, pid_t ignoredPid) {
    if (inode == 0)
        return Match::Unseen;
    const auto target = "socket:[" + std::to_string(inode) + "]";
    for (const pid_t pid : expectedPids)
        if (pid > 0 && pid != ignoredPid && ownsInode(pid, target))
            return Match::Expected;

    // An inaccessible expected owner is not confirmation. Still check for
    // visible other owners before allowing the caller's existing fallback.
    const Directory proc(opendir("/proc"));
    if (!proc)
        return Match::Unavailable;
    bool foundOther = false;
    for (;;) {
        errno = 0;
        const auto* entry = readdir(proc.get());
        if (!entry) {
            if (errno != 0)
                return Match::Unavailable;
            break;
        }
        const std::string_view name(entry->d_name);
        pid_t pid = 0;
        const auto [end, ec] = std::from_chars(name.data(), name.data() + name.size(), pid);
        if (ec != std::errc{} || end != name.end() || pid <= 0 || pid == ignoredPid)
            continue;
        if (!ownsInode(pid, target))
            continue;
        if (expectedPids.contains(pid))
            return Match::Expected;
        foundOther = true;
    }
    return foundOther ? Match::Other : Match::Unseen;
}

} // namespace td::observer_owners
