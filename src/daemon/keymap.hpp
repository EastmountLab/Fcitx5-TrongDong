/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>

namespace td {
std::string generateDefaultKeymap();

struct KeymapRoute {
    uint32_t keycode = 0;
    uint32_t mods = 0;
};

struct WaylandKeymap {
    std::string text;
    std::unordered_map<uint32_t, KeymapRoute> keys;
};
} // namespace td
