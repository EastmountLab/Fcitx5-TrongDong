/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include <cstdint>
#include <ctime>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace td::uinput {
inline constexpr int shmFd = 3;
inline constexpr int inputFd = 4;
inline constexpr unsigned maxKeys = 1024;
inline constexpr unsigned maxErase = 1024;
enum class State : uint32_t { Starting, Idle, Request, Running, Done, Stop, Failed };
enum class Result : uint32_t { Success, Rejected, Uncertain };
enum Mod : uint8_t { Shift = 1, Level3 = 2, Level5 = 4 };
inline constexpr uint16_t keyLevel3 = 84, keyLevel5 = 195;

struct Chord {
    uint16_t key = 0;
    uint8_t mods = 0;
};
struct Region {
    uint32_t state = static_cast<uint32_t>(State::Starting);
    uint32_t result = static_cast<uint32_t>(Result::Rejected);
    uint32_t erase = 0, count = 0;
    Chord keys[maxKeys]{};
};
inline State state(const Region& mem) {
    return static_cast<State>(__atomic_load_n(&mem.state, __ATOMIC_ACQUIRE));
}
inline void setState(Region& mem, State next) {
    __atomic_store_n(&mem.state, static_cast<uint32_t>(next), __ATOMIC_RELEASE);
    (void)syscall(SYS_futex, &mem.state, FUTEX_WAKE, 1, nullptr, nullptr, 0);
}
inline bool claim(Region& mem, State before, State after) {
    auto expected = static_cast<uint32_t>(before);
    return __atomic_compare_exchange_n(&mem.state, &expected, static_cast<uint32_t>(after),
                                        false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}
inline void wait(Region& mem, State before, const timespec* timeout = nullptr) {
    (void)syscall(SYS_futex, &mem.state, FUTEX_WAIT, static_cast<uint32_t>(before),
                  timeout, nullptr, 0);
}
} // namespace td::uinput
