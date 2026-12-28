/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "dictionary.hpp"
#include "state.hpp"
#include <algorithm>
#include <cstdlib>
#include <memory>
#include <tuple>
#include <utf8proc.h>
#include <stdexcept>
#include <utility>

namespace td {
Dictionary::Dictionary(std::string bytes) : text(std::move(bytes)) {
    // The entry views borrow the immutable text owned by this Dictionary.
    const auto required = bronzecore_dictionary_load(text.data(), text.size(), nullptr, 0);
    if (required.status == BRONZECORE_DICTIONARY_OK && !required.count)
        return;
    if (required.status != BRONZECORE_DICTIONARY_NO_SPACE || !required.required)
        throw std::invalid_argument("Dictionary must contain valid UTF-8 entries");
    entries.resize(required.required);
    const auto result =
        bronzecore_dictionary_load(text.data(), text.size(), entries.data(), entries.size());
    if (result.status != BRONZECORE_DICTIONARY_OK)
        throw std::invalid_argument("Invalid dictionary entries");
    index = {entries.data(), result.count};
}

namespace {
constexpr unsigned shapeMask = 0xe0;
unsigned vietnameseMark(char32_t point) {
    switch (point) {
    case U'\u0300': return 1;
    case U'\u0301': return 2;
    case U'\u0303': return 4;
    case U'\u0309': return 8;
    case U'\u0323': return 16;
    case U'\u0302': return 32;
    case U'\u0306': return 64;
    case U'\u031b': return 128;
    default: return 0;
    }
}
constexpr unsigned stroke = 256;
} // namespace

SuggestionIndex::Key SuggestionIndex::keyFor(std::string_view word) {
    utf8proc_uint8_t* decomposed = nullptr;
    const auto size = utf8proc_map(reinterpret_cast<const utf8proc_uint8_t*>(word.data()),
                                  word.size(), &decomposed,
                                  static_cast<utf8proc_option_t>(UTF8PROC_STABLE | UTF8PROC_DECOMPOSE));
    const std::unique_ptr<utf8proc_uint8_t, decltype(&std::free)> buffer(decomposed, &std::free);
    Key key;
    for (utf8proc_ssize_t offset = 0; offset < size;) {
        utf8proc_int32_t point = 0;
        const auto bytes = utf8proc_iterate(buffer.get() + offset, size - offset, &point);
        if (bytes <= 0)
            return {};
        offset += bytes;
        const auto mark = vietnameseMark(point);
        if (mark && !key.marks.empty()) {
            key.marks.back() |= mark;
        } else if (point == U'đ' || point == U'Đ') {
            key.letters.push_back(point == U'đ' ? U'd' : U'D');
            key.marks.push_back(stroke);
        } else {
            key.letters.push_back(point);
            key.marks.push_back(0);
        }
    }
    return key;
}

SuggestionIndex::SuggestionIndex(const TdEngine& e) {
    const auto add = [&](std::string_view word, bool user) {
        auto key = keyFor(word);
        if (!key.letters.empty())
            entries_.push_back({std::move(key), std::string(word), user});
    };
    for (const auto* word : e.lexicon->acceptedWords())
        add(word, true);
    for (const auto& entry : dictionaryEntries(e)) {
        const std::string_view word(entry.word, entry.bytes);
        if (!e.lexicon->word(word))
            add(word, false);
    }
    std::sort(entries_.begin(), entries_.end(), [](const auto& a, const auto& b) {
        return std::tie(a.key.letters, a.word) < std::tie(b.key.letters, b.word);
    });
}

std::array<std::string_view, 3> SuggestionIndex::match(std::string_view prefix) const {
    const auto query = keyFor(prefix);
    std::array<std::string_view, 3> out{};
    if (query.letters.empty())
        return out;
    using Score = std::tuple<bool, size_t, bool, bool, size_t, std::string_view>;
    std::array<Score, 3> scores{};
    auto it = std::lower_bound(entries_.begin(), entries_.end(), query.letters,
                               [](const Entry& entry, const auto& letters) {
                                   return entry.key.letters < letters;
                               });
    for (; it != entries_.end() && it->key.letters.starts_with(query.letters); ++it) {
        if (it->word == prefix)
            continue;
        bool compatible = true;
        size_t shapeChanges = 0;
        for (size_t i = 0; i < query.marks.size(); ++i) {
            const auto actual = it->key.marks[i], typed = query.marks[i];
            compatible &= (actual & typed) == typed;
            shapeChanges += (actual & (shapeMask | stroke)) != (typed & (shapeMask | stroke));
        }
        if (!compatible)
            continue;
        const bool unaccented = std::ranges::all_of(it->key.marks, [](unsigned flags) { return flags == 0; });
        const Score score{it->key.letters != query.letters, shapeChanges, unaccented, !it->user,
                          it->key.letters.size(), it->word};
        for (size_t i = 0; i < out.size(); ++i) {
            if (!out[i].empty() && !(score < scores[i]))
                continue;
            for (size_t j = out.size() - 1; j > i; --j) {
                out[j] = out[j - 1];
                scores[j] = scores[j - 1];
            }
            out[i] = it->word;
            scores[i] = score;
            break;
        }
    }
    return out;
}
std::vector<std::string> SuggestionIndex::alternatives(std::string_view prefix,
                                                        BronzeCoreConfig config) const {
    auto key = keyFor(prefix);
    std::vector<std::string> out;
    for (auto word : match(prefix)) {
        if (!word.empty() && std::ranges::find(out, word) == out.end())
            out.emplace_back(word);
    }
    if (key.letters.empty() || key.letters.size() > 8)
        return out;

    constexpr std::string_view baseVowels = "aeiouy";
    const auto vowel = [&](char32_t c) {
        return c <= 127 && baseVowels.find(static_cast<char>(c | 32)) != baseVowels.npos;
    };
    const auto vowelCount = std::ranges::count_if(key.letters, vowel);
    if (vowelCount > 3)
        return out;
    constexpr std::array<std::string_view, 6> tones{"", "́", "̀", "̉", "̃", "̣"};
    constexpr std::array<std::string_view, 3> a{"", "̂", "̆"};
    constexpr std::array<std::string_view, 2> e{"", "̂"};
    constexpr std::array<std::string_view, 3> o{"", "̂", "̛"};
    constexpr std::array<std::string_view, 2> u{"", "̛"};
    constexpr std::array<std::string_view, 1> plain{""};

    std::string trial;
    const auto emitTones = [&](size_t position) {
        for (auto tone : tones) {
            BronzeCore state{};
            if (!tone.empty())
                trial.insert(position, tone);
            const bool imported = bronzecore_import(&state, config, trial.c_str()) != 0;
            if (!tone.empty())
                trial.erase(position, tone.size());
            if (!imported || !bronzecore_valid(&state, config))
                continue;
            char buffer[BRONZECORE_OUTPUT_CAPACITY]{};
            const auto rendered = bronzecore_render(&state, config, nullptr, buffer, sizeof buffer);
            if (rendered.status != BRONZECORE_OUTPUT_OK || !rendered.bytes)
                continue;
            const std::string_view word(buffer, rendered.bytes);
            if (word != prefix && std::ranges::find(out, word) == out.end())
                out.emplace_back(word);
        }
    };
    // Keep the written consonants. Enumerate diacritic shapes together,
    // and allow replacing one written vowel with any fitting vowel.
    const auto visit = [&](auto&& recurse, size_t i, size_t tonePosition, size_t substitute) -> void {
        if (i == key.letters.size()) {
            emitTones(tonePosition);
            return;
        }
        const char32_t c = key.letters[i], lower = c | 32;
        if (lower < U'a' || lower > U'z')
            return;
        const auto saved = trial.size();
        if (!vowel(c)) {
            if (key.marks[i] == stroke)
                trial += c == U'D' ? "Đ" : "đ";
            else
                trial += static_cast<char>(c);
            recurse(recurse, i + 1, tonePosition, substitute);
        } else {
            const auto addVowel = [&](char base) {
                std::span<const std::string_view> choices = plain;
                switch (base) {
                case 'a': choices = a; break;
                case 'e': choices = e; break;
                case 'o': choices = o; break;
                case 'u': choices = u; break;
                }
                for (auto shape : choices) {
                    trial += static_cast<char>(c == lower ? base : base - 'a' + 'A');
                    trial += shape;
                    recurse(recurse, i + 1,
                            tonePosition == std::string::npos ? trial.size() : tonePosition,
                            substitute);
                    trial.resize(saved);
                }
            };
            if (i == substitute) {
                for (char base : baseVowels) {
                    if (static_cast<char32_t>(base) != lower)
                        addVowel(base);
                }
            } else
                addVowel(static_cast<char>(lower));
        }
        trial.resize(saved);
    };
    const auto none = std::string::npos;
    if (vowelCount) {
        visit(visit, 0, none, none);
        for (size_t i = 0; i < key.letters.size(); ++i) {
            if (vowel(key.letters[i]))
                visit(visit, 0, none, i);
        }
    } else if (key.letters.size() < 8) {
        // Without a written vowel, suggest a single nucleus between the
        // existing consonants rather than guessing extra consonants.
        const bool allCaps = key.letters.size() > 1 &&
            std::ranges::all_of(key.letters, [](char32_t c) { return c >= U'A' && c <= U'Z'; });
        for (size_t i = 0; i <= key.letters.size(); ++i) {
            key.letters.insert(i, 1, allCaps ? U'A' : U'a');
            key.marks.insert(key.marks.begin() + i, 0);
            visit(visit, 0, none, none);
            visit(visit, 0, none, i);
            key.marks.erase(key.marks.begin() + i);
            key.letters.erase(i, 1);
        }
    }
    return out;
}
} // namespace td
