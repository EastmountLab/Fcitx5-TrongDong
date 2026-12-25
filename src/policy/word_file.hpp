/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include <string>
#include <string_view>

namespace td {
constexpr size_t maxConfig = 4 * 1024 * 1024;

std::string readWordFile(const std::string&, const char* kind);
void exportLexicon(const std::string&, std::string_view);

} // namespace td
