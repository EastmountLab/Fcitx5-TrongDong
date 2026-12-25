/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "config/settings.hpp"
#include <string>
#include <string_view>

namespace td::frontend {
std::string_view statusIconName(config::IconStyle, std::string_view custom = {});
std::string exportStatusIcon(std::string_view name);
} // namespace td::frontend
