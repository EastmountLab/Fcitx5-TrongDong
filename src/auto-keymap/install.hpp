/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include "auto-keymap.hpp"
#include <vector>

namespace td {
std::vector<std::string> sourceLanguages(std::string_view layout, std::string_view variant,
                                         std::string_view compiled);
void installAutoKeymap(const WaylandKeymap& map, std::string_view name,
                       const std::vector<std::string>& languages);
}
