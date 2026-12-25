/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "editors.hpp"

#if TD_ANDROID_CONFIG
#include "policy/text.hpp"
#include <stdexcept>

namespace td::config {
std::vector<std::string> androidLexiconOptionRows(const fcitx::RawConfig& raw) {
    std::vector<LexiconEntry> entries;
    raw.visitSubItems([&](const fcitx::RawConfig& row, const std::string&) {
        const auto kind = row.get("Kind");
        const auto* word = row.valueByPath("Word");
        LexiconKind parsed;
        if (!kind || !unmarshallOption(parsed, *kind, false) || !word || td::trim(*word).empty())
            throw std::invalid_argument("Invalid Android word rule");
        entries.emplace_back().load(row);
        return true;
    });
    return lexiconOptionRows(entries);
}
} // namespace td::config
#endif
