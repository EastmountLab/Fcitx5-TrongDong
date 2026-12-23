// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "bronzecore.h"
#include <span>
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
} // namespace td
