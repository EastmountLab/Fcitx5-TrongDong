/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "bronzecore.h"
#include <array>
#include <span>
#include <string_view>
#include <string>
#include <vector>

struct TdEngine;

namespace td {
struct Dictionary {
    const std::string text;
    std::vector<BronzeCoreDictionaryEntry> entries;
    BronzeCoreDictionary index{};

    explicit Dictionary(std::string);
};
std::span<const BronzeCoreDictionaryEntry> dictionaryEntries(const TdEngine&);

class SuggestionIndex {
public:
    explicit SuggestionIndex(const TdEngine&);
    std::array<std::string_view, 3> match(std::string_view prefix) const;
    std::vector<std::string> alternatives(std::string_view prefix, BronzeCoreConfig config) const;

private:
    struct Key {
        std::u32string letters;
        std::vector<unsigned> marks;
    };
    struct Entry {
        Key key;
        std::string word;
        bool user;
    };
    static Key keyFor(std::string_view word);
    std::vector<Entry> entries_;
};
} // namespace td
