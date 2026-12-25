/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "snapshot.hpp"
#include <string_view>

namespace td {
constexpr size_t maxExpansion = 4096;
inline bool printable(uint32_t key) { return key >= 32 && key <= 126; }
inline bool nonWord(uint32_t k) {
    return !((k >= 'a' && k <= 'z') || (k >= 'A' && k <= 'Z') || (k >= '0' && k <= '9'));
}
bool append(TdPlan&, std::string_view);
bool preedit(TdPlan&, std::string_view);
bool ownedPlan(TdContext&, Lane, const std::optional<Snapshot>&, std::string_view finalWord,
               std::string_view next, bool unicodeNfd, TdPlan&);
void setOwned(TdContext&, Lane, std::string_view shown, uint32_t key, const TdPlan&);
bool literalCommit(Lane, uint32_t key, TdPlan& final, TdPlan&);
void cancelWord(TdContext&, Lane, const std::optional<Snapshot>&, TdPlan&);

} // namespace td
