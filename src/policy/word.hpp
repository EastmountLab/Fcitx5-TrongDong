// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "state.hpp"
#include <array>

namespace td {

std::string_view raw(const BronzeCore&, WordBuffer&);
const std::string* explicitExpansion(const Lexicon&, std::string_view raw, std::string_view shown);
bool finish(const TdEngine&, Codec, const BronzeCore&, std::string_view raw, bool automatic,
            bool explicitMacro, TdPlan&, std::string* encoded = nullptr);
std::array<std::string_view, 3> suggestions(const TdEngine&, const BronzeCore&);
void fillSuggestions(const TdEngine&, const BronzeCore&, TdPlan&);
bool restorePreeditStep(const TdEngine&, TdContext&, uint32_t key, TdPlan&);
void wordStep(const TdEngine&, TdContext&, Lane, const std::optional<Snapshot>&, uint32_t key,
              TdPlan&);

} // namespace td
