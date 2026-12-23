// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <optional>
#include <string_view>

namespace td {
bool canonicalEqual(std::string_view left, std::string_view right);
std::optional<size_t> canonicalSuffix(std::string_view text, std::string_view suffix);
} // namespace td
