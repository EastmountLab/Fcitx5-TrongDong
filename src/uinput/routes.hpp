/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "codec-id.hpp"
#include "protocol.hpp"

#include <optional>
#include <string_view>
#include <unordered_map>
#include <xkbcommon/xkbcommon.h>

namespace td::uinput {
using Routes = std::unordered_map<uint32_t, Chord>;
Routes findRoutes(xkb_keymap* keymap, std::optional<uint32_t> group, Codec codec = Codec::Unicode);
bool matchesPhysicalPress(const Routes& routes, char32_t cp, uint32_t xkbCode, bool shift);
Routes findRoutes(std::string_view map, std::optional<uint32_t> group,
                  Codec codec = Codec::Unicode);
} // namespace td::uinput
