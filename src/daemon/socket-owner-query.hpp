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
#include <span>
#include <unordered_map>
#include <vector>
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

struct Query {
    uint64_t inode;
    const std::set<pid_t>& expected;
};

// The inventory belongs to this verification batch only. Do not reuse a
// negative ownership result on a later connect or refresh.
inline std::vector<Match> findOwners(std::span<const Query> queries, pid_t ignoredPid) {
    if (queries.empty())
        return {};
    if (queries.size() == 1)
        return {findOwner(queries[0].inode, queries[0].expected, ignoredPid)};

    std::vector<Match> matches(queries.size(), Match::Unseen);
    std::unordered_map<uint64_t, std::vector<size_t>> unresolved;
    for (size_t i = 0; i < queries.size(); ++i) {
        if (!queries[i].inode)
            continue;
        unresolved[queries[i].inode].push_back(i);
    }
    const auto scan = [&](pid_t pid) {
        const auto path = "/proc/" + std::to_string(pid) + "/fd";
        const Directory fds(opendir(path.c_str()));
        if (!fds)
            return;
        const int fd = dirfd(fds.get());
        while (const auto* entry = readdir(fds.get())) {
            if (entry->d_name[0] == '.')
                continue;
            char target[64];
            const auto n = readlinkat(fd, entry->d_name, target, sizeof(target));
            if (n <= 0)
                continue;
            const std::string_view link(target, static_cast<size_t>(n));
            if (link.size() < 10 || !link.starts_with("socket:[") || link.back() != ']')
                continue;
            uint64_t inode = 0;
            const auto tail = link.data() + link.size() - 1;
            const auto [end, ec] = std::from_chars(link.data() + 8, tail, inode);
            if (ec != std::errc{} || end != tail)
                continue;
            auto hit = unresolved.find(inode);
            if (hit == unresolved.end())
                continue;
            auto& users = hit->second;
            std::erase_if(users, [&](size_t i) {
                if (queries[i].expected.contains(pid)) {
                    matches[i] = Match::Expected;
                    return true;
                }
                matches[i] = Match::Other;
                return false;
            });
            if (users.empty()) {
                unresolved.erase(hit);
                if (unresolved.empty())
                    break;
            }
        }
    };
    std::set<pid_t> preferred;
    for (const auto& query : queries)
        preferred.insert(query.expected.begin(), query.expected.end());
    for (const pid_t pid : preferred)
        if (pid > 0 && pid != ignoredPid && !unresolved.empty())
            scan(pid);
    if (unresolved.empty())
        return matches;
    const Directory proc(opendir("/proc"));
    bool complete = false;
    if (proc) {
        while (!unresolved.empty()) {
            errno = 0;
            const auto* entry = readdir(proc.get());
            if (!entry) {
                complete = errno == 0;
                break;
            }
            const std::string_view name(entry->d_name);
            pid_t pid = 0;
            const auto [end, ec] = std::from_chars(name.data(), name.data() + name.size(), pid);
            if (ec != std::errc{} || end != name.end() || pid <= 0 || pid == ignoredPid)
                continue;
            // Recheck preferred PIDs in the walk as the single query does:
            // an expected owner can become visible during this batch.
            scan(pid);
        }
    }
    if (!complete)
        for (const auto& [inode, users] : unresolved) {
            (void)inode;
            for (const size_t i : users)
                matches[i] = Match::Unavailable;
        }
    return matches;
}

} // namespace td::observer_owners
