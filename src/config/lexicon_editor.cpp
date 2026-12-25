/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "lexicon_editor.hpp"
#include "policy/lexicon.hpp"
#include <algorithm>
#include <array>

namespace td::config {
namespace {
constexpr std::array<std::string_view, 4> kinds{"macro", "explicit", "accept", "keep_raw"};
bool expands(LexiconKind kind) {
    return kind == LexiconKind::Macro || kind == LexiconKind::Explicit;
}
} // namespace

std::vector<LexiconEntry> lexiconEditorRows(std::string_view text) {
    std::vector<LexiconEntry> rows;
    while (!text.empty()) {
        auto row = td::cut(text, '\n');
        if (row.empty() || row.starts_with('#'))
            continue;
        const auto kind = std::ranges::find(kinds, td::cut(row, '\t'));
        if (kind == kinds.end())
            continue;
        auto& entry = rows.emplace_back();
        entry.kind.setValue(static_cast<LexiconKind>(kind - kinds.begin()));
        entry.word.setValue(lexiconFieldUnescape(td::cut(row, '\t')));
        if (expands(*entry.kind))
            entry.expansion.setValue(lexiconFieldUnescape(row));
    }
    return rows;
}

std::vector<std::string> lexiconOptionRows(const std::vector<LexiconEntry>& entries) {
    std::vector<std::string> rows;
    rows.reserve(entries.size());
    for (const auto& entry : entries) {
        std::string row(kinds[static_cast<size_t>(*entry.kind)]);
        row += '\t';
        lexiconFieldEscapeInto(row, *entry.word);
        if (expands(*entry.kind)) {
            row += '\t';
            lexiconFieldEscapeInto(row, *entry.expansion);
        }
        rows.push_back(std::move(row));
    }
    return rows;
}
} // namespace td::config
