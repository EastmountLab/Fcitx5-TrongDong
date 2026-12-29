/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "socket-owner-cache.hpp"
#include <cassert>

int main() {
    using namespace td::observer_owners;
    using namespace std::chrono_literals;
    Snapshot cache;
    const auto start = Snapshot::Clock::time_point{} + 10s;
    const Inodes wanted{50, 51};
    const std::vector<pid_t> servers{7};
    const OwnerTable owners{{50, {{7, 13}}}, {99, {{7, 14}}}};
    OwnerTable result;
    const auto valid = [](uint64_t inode, Descriptor descriptor) {
        return inode == 50 && descriptor.pid == 7 && descriptor.fd == 13;
    };
    assert(!cache.reuse(start, servers, wanted, valid, result));
    cache.remember(start, servers, wanted, owners);
    assert(cache.reuse(start + 500ms, servers, wanted, valid, result));
    assert(result.size() == 1 && result.at(50).front().fd == 13);
    assert(!cache.reuse(start + 500ms, {8}, wanted, valid, result));
    assert(!cache.reuse(start + 500ms, servers, {50, 52}, valid, result));
    assert(!cache.reuse(start + 500ms, servers, wanted,
                        [](uint64_t, Descriptor) { return false; }, result));
    assert(!cache.reuse(start + 1s, servers, wanted, valid, result));
    cache.remember(start, servers, {51}, owners);
    assert(cache.reuse(start + 500ms, servers, {51}, valid, result));
    assert(result.empty() && cache.hadOwners());
    cache.clear();
    assert(!cache.hadOwners());
    assert(!cache.reuse(start, servers, wanted, valid, result));
}
