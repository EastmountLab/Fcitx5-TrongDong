/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include <array>

namespace td::compose {

// Reference layout used by the daemon Compose keymap builder.
inline constexpr char layout[] = "vn";
inline constexpr char variant[] = "us";
inline constexpr std::array tones{"dead_grave", "dead_acute", "dead_hook", "dead_tilde",
                                  "dead_belowdot"};
inline constexpr std::array vowels{
    std::array{"a", "A"},
    std::array{"abreve", "Abreve"},
    std::array{"acircumflex", "Acircumflex"},
    std::array{"e", "E"},
    std::array{"ecircumflex", "Ecircumflex"},
    std::array{"i", "I"},
    std::array{"o", "O"},
    std::array{"ocircumflex", "Ocircumflex"},
    std::array{"ohorn", "Ohorn"},
    std::array{"u", "U"},
    std::array{"uhorn", "Uhorn"},
    std::array{"y", "Y"},
};
inline constexpr std::array strokedD{"dstroke", "Dstroke"};

} // namespace td::compose
