/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "protocol.hpp"

#include <array>
#include <linux/input.h>
#include <span>

namespace td::uinput {
inline constexpr std::array<uint16_t, 3> modifierKeys{KEY_LEFTSHIFT, keyLevel3, keyLevel5};
constexpr bool textKey(uint16_t key) {
    return (key >= KEY_1 && key <= KEY_EQUAL) || (key >= KEY_Q && key <= KEY_RIGHTBRACE) ||
           (key >= KEY_A && key <= KEY_GRAVE) ||
           (key >= KEY_BACKSLASH && key <= KEY_KPASTERISK && key != KEY_RIGHTSHIFT) ||
           key == KEY_SPACE || (key >= KEY_KP7 && key <= KEY_KPDOT) || key == KEY_102ND ||
           key == KEY_KPSLASH || key == KEY_KPEQUAL || key == KEY_KPCOMMA ||
           key == KEY_KPLEFTPAREN || key == KEY_KPRIGHTPAREN || key == KEY_KPPLUSMINUS ||
           (key >= KEY_F13 && key <= KEY_F19) || key == 421U || key == 423U || key == 432U;
}
bool createKeyboard(int fd);
bool encodeBatch(unsigned erase, std::span<const Chord> keys, std::span<input_event> output,
                 size_t& used);
} // namespace td::uinput
