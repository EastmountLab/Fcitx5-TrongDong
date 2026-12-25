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
} // namespace td
