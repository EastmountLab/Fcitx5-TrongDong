/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "keymap.hpp"

namespace td {
std::string queryWaylandKeymap();
WaylandKeymap buildAutoKeymap(std::string_view original);
} // namespace td
