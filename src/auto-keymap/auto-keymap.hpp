/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include "../codec-id.hpp"
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

namespace td {
inline constexpr std::size_t kAutoKeymapMaxSize = 1U << 20;

struct KeymapRoute {
    uint32_t keycode = 0;
    uint32_t mods = 0;
};

struct WaylandKeymap {
    std::string text;
    std::unordered_map<uint32_t, KeymapRoute> keys;
};
WaylandKeymap buildAutoKeymap(std::string_view original, Codec codec = Codec::Unicode);
} // namespace td
