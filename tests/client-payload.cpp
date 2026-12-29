/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "client-payload.hpp"
#include <array>
#include <cassert>

int main() {
    constexpr std::array<uint32_t, 1> seats{4}, bases{7}, surfaces{9}, tops{11};
    auto limit = [&](uint32_t op, uint32_t size, uint32_t id) {
        return td::clientPayloadLimit(op, size, id, seats, bases, surfaces, tops);
    };
    assert(limit(0, 32, 99) == 28);
    assert(limit(0, 12, 99) == 0);
    assert(limit(1, 12, 4) == 4 && limit(1, 12, 9) == 4);
    assert(limit(1, 16, 4) == 0 && limit(1, 12, 11) == 0);
    assert(limit(2, 16, 7) == 8 && limit(2, 16, 9) == 0);
    assert(limit(3, 140, 11) == 131 && limit(3, 140, 9) == 0);
    assert(limit(4, 12, 11) == 0);
}
