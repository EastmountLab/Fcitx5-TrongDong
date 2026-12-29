/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "wire-noise.h"
#include <cassert>

int main() {
    constexpr __u32 keyboard = 8;
    __u32 pair[] = {14, 12U << 16, 100, 1, (12U << 16) | 1U, 14};
    assert(td_wire_noise(pair, 24, keyboard));
    assert(td_wire_noise(pair + 3, 12, keyboard));
    assert(td_wire_noise(pair, 24, 0));
    assert(td_wire_noise(pair + 3, 12, 0));
    assert(!td_wire_noise(pair, 12, keyboard));
    assert(!td_wire_noise(pair, 23, keyboard));
    assert(!td_wire_noise(pair, 28, keyboard));
    pair[0] = pair[5] = keyboard;
    assert(!td_wire_noise(pair, 24, keyboard));
    assert(!td_wire_noise(pair + 3, 12, keyboard));
    pair[0] = 14;
    pair[5] = 15;
    assert(!td_wire_noise(pair, 24, keyboard));
    pair[5] = 14;
    pair[4] = (12U << 16) | 2U;
    assert(!td_wire_noise(pair, 24, keyboard));
}
