/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "lexicon.hpp"
#include <algorithm>

#include <stdexcept>
#include <utility>

namespace td {
std::string lexiconFieldUnescape(string_view field) {
    std::string value;
    value.reserve(field.size());
    for (size_t i = 0; i < field.size(); ++i) {
        const auto ch = field[i];
        if (ch != '\\') {
            value += ch;
            continue;
        }
        if (++i == field.size()) {
            throw std::invalid_argument("incomplete escape");
        }
        switch (field[i]) {
        case '\\':
            value += '\\';
            break;
        case 't':
            value += '\t';
            break;
        case 'r':
            value += '\r';
            break;
        case 'n':
            value += '\n';
            break;
        default:
            throw std::invalid_argument("invalid escape");
        }
    }
    return value;
}
void lexiconFieldEscapeInto(std::string& out, string_view value) {
    for (char ch : value) {
        switch (ch) {
        case '\\':
            out += "\\\\";
            break;
        case '\t':
            out += "\\t";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\n':
            out += "\\n";
            break;
        default:
            out += ch;
        }
    }
}
namespace {
void checkToken(string_view word) {
    if (word.empty() || anyScalar(word, [](auto c) { return whitespace(c) || control(c); })) {
        throw std::invalid_argument("invalid token");
    }
}
template <class Map>
auto lookup(const Map& map, string_view key) -> const typename Map::mapped_type* {
    const auto it = map.find(key);
    return it == map.end() ? nullptr : &it->second;
}
template <class Map> void mergeInto(Map& base, Map next) {
    for (auto& [key, value] : next) {
        base.insert_or_assign(key, std::move(value));
    }
}
} // namespace

Lexicon Lexicon::parse(string_view text, bool plainWords) {
    if (!utf8Valid(text)) {
        throw std::invalid_argument("invalid UTF-8");
    }
    if (text.starts_with("\xef\xbb\xbf")) {
        text.remove_prefix(3);
    }
    Lexicon result;
    for (size_t lineNo = 1; !text.empty(); ++lineNo) {
        auto row = cut(text, '\n');
        if (row.ends_with('\r')) {
            row.remove_suffix(1);
        }
        if (trim(row).empty() || trim(row).starts_with('#')) {
            continue;
        }
        try {
            if (plainWords) {
                const auto word = trim(row);
                checkToken(word);
                result.words_.try_emplace(std::string(word), Word::Accept);
                continue;
            }
            if (row.find('\t') == row.npos) {
                throw std::invalid_argument("missing field");
            }
            const auto kind = cut(row, '\t');
            const bool macro = kind == "macro" || kind == "explicit";
            if ((row.find('\t') != row.npos) != macro) {
                throw std::invalid_argument("wrong field count");
            }
            auto word = lexiconFieldUnescape(cut(row, '\t'));
            checkToken(word);
            bool inserted;
            if (macro) {
                if (row.find('\t') != row.npos) {
                    throw std::invalid_argument("wrong field count");
                }
                auto value = lexiconFieldUnescape(row);
                if (value.empty() || anyScalar(value, [](auto c) {
                        return control(c) && c != '\t' && c != '\r' && c != '\n';
                    })) {
                    throw std::invalid_argument("invalid macro expansion");
                }
                auto& entries = kind == "macro" ? result.automatic_ : result.explicit_;
                inserted = entries.emplace(std::move(word), std::move(value)).second;
            } else if (kind == "accept" || kind == "keep_raw") {
                inserted =
                    result.words_
                        .emplace(std::move(word), kind == "accept" ? Word::Accept : Word::KeepRaw)
                        .second;
            } else {
                throw std::invalid_argument("unknown record");
            }
            if (!inserted) {
                throw std::invalid_argument("duplicate key");
            }
        } catch (const std::invalid_argument& error) {
            throw std::invalid_argument("line " + std::to_string(lineNo) + ": " + error.what());
        }
    }
    return result;
}

std::string Lexicon::serialize() const {
    std::string out = "# Trống Đồng lexicon v1\n";
    for (const auto& [word, kind] : words_) {
        out += kind == Word::Accept ? "accept\t" : "keep_raw\t";
        lexiconFieldEscapeInto(out, word);
        out += '\n';
    }
    for (const auto& [name, list] :
         {std::pair{"macro\t", &automatic_}, std::pair{"explicit\t", &explicit_}}) {
        for (const auto& [key, value] : *list) {
            out += name;
            lexiconFieldEscapeInto(out, key);
            out += '\t';
            lexiconFieldEscapeInto(out, value);
            out += '\n';
        }
    }
    return out;
}
void Lexicon::merge(Lexicon other) {
    mergeInto(words_, std::move(other.words_));
    mergeInto(automatic_, std::move(other.automatic_));
    mergeInto(explicit_, std::move(other.explicit_));
}
std::optional<Word> Lexicon::word(string_view value) const {
    if (const auto* found = lookup(words_, value)) {
        return *found;
    }
    return {};
}
bool Lexicon::keepRawPrefix(string_view value) const {
    if (value.empty() || keepRawNative_.empty())
        return false;
    const auto it = std::ranges::lower_bound(keepRawNative_, value);
    return it != keepRawNative_.end() && it->starts_with(value);
}
const std::string* Lexicon::automatic(string_view value) const { return lookup(automatic_, value); }
const std::string* Lexicon::explicitMacro(string_view value) const {
    return lookup(explicit_, value);
}
std::array<string_view, 3> Lexicon::suggestions(string_view prefix) const {
    std::array<string_view, 3> result{};
    if (!prefix.empty()) {
        size_t count = 0;
        for (auto it = words_.upper_bound(prefix);
             it != words_.end() && it->first.starts_with(prefix) && count < result.size(); ++it) {
            if (it->second == Word::Accept) {
                result[count++] = it->first;
            }
        }
    }
    return result;
}
void Lexicon::prepareCore() {
    acceptedNative_.clear();
    keepRawNative_.clear();
    for (const auto& [value, meaning] : words_) {
        if (meaning == Word::Accept)
            acceptedNative_.push_back(value.c_str());
        else
            keepRawNative_.emplace_back(value);
    }

    auto build = [](auto& out, const Macros& source, unsigned flags) {
        out.clear();
        out.reserve(source.size());
        for (const auto& [trigger, value] : source)
            out.push_back({trigger.c_str(), value.c_str(), nullptr, flags});
    };
    build(autoNative_, automatic_, BRONZECORE_MACRO_AUTO | BRONZECORE_MACRO_RAW);
    // The existing explicit lookup prioritizes raw over composed, and
    // explicit entries over automatic entries. Separate views preserve it.
    build(explicitNative_[0], explicit_, BRONZECORE_MACRO_EXPLICIT | BRONZECORE_MACRO_RAW);
    build(explicitNative_[1], explicit_, BRONZECORE_MACRO_EXPLICIT);
    build(explicitNative_[2], automatic_, BRONZECORE_MACRO_EXPLICIT | BRONZECORE_MACRO_RAW);
    build(explicitNative_[3], automatic_, BRONZECORE_MACRO_EXPLICIT);
}

BronzeCoreLexicon Lexicon::core(const BronzeCoreDictionary* dictionary, bool automatic) const {
    return {automatic ? autoNative_.data() : nullptr, automatic ? autoNative_.size() : 0,
            acceptedNative_.data(), acceptedNative_.size(), dictionary};
}

} // namespace td
