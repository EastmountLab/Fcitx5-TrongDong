/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include <chrono>
#include <cstdint>
#include <sys/types.h>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace td::observer_owners {

struct Descriptor {
    pid_t pid = 0;
    int   fd  = -1;
};

using OwnerTable = std::unordered_map<uint64_t, std::vector<Descriptor>>;
using Inodes = std::unordered_set<uint64_t>;

class Snapshot {
public:
    using Clock = std::chrono::steady_clock;

    void remember(Clock::time_point now, std::vector<pid_t> pids, Inodes inodes,
                  const OwnerTable& owners) {
        pids_ = std::move(pids);
        inodes_ = std::move(inodes);
        until_ = now + std::chrono::seconds(1);
        hadOwners_ = !owners.empty();
        owners_.clear();
        for (const auto inode : inodes_) {
            const auto it = owners.find(inode);
            if (it != owners.end())
                owners_.emplace(inode, it->second);
        }
    }

    template<typename StillOwns>
    [[nodiscard]] bool reuse(Clock::time_point now, const std::vector<pid_t>& pids,
                             const Inodes& inodes, StillOwns stillOwns, OwnerTable& out) const {
        if (now >= until_ || pids != pids_ || inodes != inodes_)
            return false;
        for (const auto& [inode, descriptors] : owners_) {
            for (const auto& descriptor : descriptors) {
                if (!stillOwns(inode, descriptor))
                    return false;
            }
        }
        out = owners_;
        return true;
    }

    [[nodiscard]] bool hadOwners() const { return hadOwners_; }

    void clear() { *this = {}; }

private:
    Clock::time_point until_{};
    std::vector<pid_t> pids_;
    Inodes inodes_;
    OwnerTable owners_;
    bool hadOwners_ = false;
};

} // namespace td::observer_owners
