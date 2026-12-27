/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include "bronzecore.h"
#include "text.hpp"
#include <array>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace td {
enum class Word { Accept, KeepRaw };
std::string lexiconFieldUnescape(string_view);
void lexiconFieldEscapeInto(std::string&, string_view);

class Lexicon {
  public:
    static Lexicon parse(string_view text, bool plainWords = false);
    std::string serialize() const;
    void merge(Lexicon other);
    bool hasKeepRaw() const { return !keepRawNative_.empty(); }
    std::optional<Word> word(string_view value) const;
    bool keepRawPrefix(string_view value) const;
    const std::string* automatic(string_view trigger) const;
    const std::string* explicitMacro(string_view trigger) const;
    std::array<string_view, 3> suggestions(string_view word) const;
    void prepareCore();
    std::span<const char* const> acceptedWords() const { return acceptedNative_; }
    BronzeCoreLexicon core(const BronzeCoreDictionary*, bool automatic) const;
    const std::array<std::vector<BronzeCoreMacro>, 4>& explicitCore() const {
        return explicitNative_;
    }
    bool operator==(const Lexicon& rhs) const {
        return words_ == rhs.words_ && automatic_ == rhs.automatic_ && explicit_ == rhs.explicit_;
    }

  private:
    using Macros = std::map<std::string, std::string, std::less<>>;
    std::map<std::string, Word, std::less<>> words_;
    Macros automatic_, explicit_;
    std::vector<const char*> acceptedNative_;
    std::vector<string_view> keepRawNative_;
    std::vector<BronzeCoreMacro> autoNative_;
    std::array<std::vector<BronzeCoreMacro>, 4> explicitNative_;
};
} // namespace td
