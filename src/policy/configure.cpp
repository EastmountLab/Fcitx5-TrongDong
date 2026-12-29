/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "dictionary.hpp"
#include "keymap.hpp"
#include "state.hpp"
#include "word_file.hpp"
#include <algorithm>
#include <array>
#include <stdexcept>
#include <utility>

namespace td {
namespace {
std::string normalizeInline(string_view text) {
    std::string result;
    while (!text.empty()) {
        const auto line = cut(text, '\n');
        unsigned replacements = line.starts_with("macro|") || line.starts_with("explicit|") ? 2 : 1;
        if (line.find('\t') != line.npos) {
            replacements = 0;
        }
        for (char ch : line) {
            if (ch == '|' && replacements) {
                ch = '\t';
                --replacements;
            }
            result += ch;
        }
        result += '\n';
    }
    return result;
}
} // namespace

TdEngine configure(const TdEngine& previous, const TdConfig& c) {
    const std::array flags = {c.modern,       c.grapheme,     c.nfd,
                              c.macros_auto,  c.suggestions,   c.free_marking,
                              c.auto_segment, c.common_dictionary, c.foreign_onset, c.allow_private_input};
    if (c.mode >= modes.size() ||
#if TD_WITH_DIRECT
        c.fallback >= fallbacks.size() ||
#endif
        c.codec >= codecNames.size() || c.map > mapTelex ||
        c.pending > 2 || c.spell > 2 || c.restore > 2 ||
        std::ranges::any_of(flags, [](auto flag) { return flag > 1; })) {
        throw std::invalid_argument("Invalid configuration enum or boolean");
    }
    const auto configText = [](TdBytes bytes, size_t max) {
        const auto text = view(bytes, max);
        if (!text)
            throw std::invalid_argument("Invalid UTF-8 or configuration too large");
        return *text;
    };
    TdEngine next;
    next.cfg = BRONZECORE_CFG(c.pending, BRONZECORE_PENDING_SHIFT) |
               BRONZECORE_CFG(c.modern, BRONZECORE_STYLE_SHIFT) |
               BRONZECORE_CFG(c.grapheme, BRONZECORE_BACKSPACE_SHIFT) |
               BRONZECORE_CFG(c.spell, BRONZECORE_SPELL_SHIFT) |
               BRONZECORE_CFG(c.restore, BRONZECORE_RESTORE_SHIFT) |
               BRONZECORE_CFG(c.free_marking || c.auto_segment, BRONZECORE_MARK_SHIFT) |
               BRONZECORE_CFG(c.foreign_onset, BRONZECORE_FOREIGN_ONSET_SHIFT);
    if (!bronzecore_config_valid(next.cfg)) {
        throw std::invalid_argument("Invalid core config");
    }
    next.map = c.map;
    if (c.map == mapCustom) {
        auto rules = customRules(configText(c.custom, 2048));
        next.indexed = previous.map == mapCustom && previous.indexed && previous.indexed->rules == rules
                           ? previous.indexed
                           : std::make_shared<const KeyIndex>(std::move(rules));
    } else if (c.map == mapTelexVniViqr || c.map == mapTelexVni) {
        const auto makeIndex = [](uint8_t id) {
            const auto map = builtinMap(id);
            return std::make_shared<const KeyIndex>(
                std::vector<BronzeCoreRule>(map.rules, map.rules + map.count));
        };
        if (c.map == mapTelexVni) {
            static const auto two = makeIndex(mapTelexVni);
            next.indexed = two;
        } else {
            static const auto three = makeIndex(mapTelexVniViqr);
            next.indexed = three;
        }
    }
    next.clearTone = clearToneKeys(next.keymap());
    next.profiles = readAppProfiles(configText(c.app_profiles, maxConfig));
    next.codec = c.codec;
#if TD_WITH_DIRECT
    next.fallback = c.fallback;
#endif
    const std::string importPath(configText(c.import_path, 4096));
    const std::string exportPath(configText(c.export_path, 4096));
    auto inlineLexicon = Lexicon::parse(normalizeInline(configText(c.lexicon, maxConfig)));
    auto lexicon = std::make_shared<Lexicon>();
    if (!importPath.empty()) {
        auto suffix = importPath.substr(importPath.size() >= 4 ? importPath.size() - 4 : 0);
        std::ranges::transform(suffix, suffix.begin(), [](char ch) {
            return static_cast<char>(ch >= 'A' && ch <= 'Z' ? ch + ('a' - 'A') : ch);
        });
        *lexicon = Lexicon::parse(readWordFile(importPath, "Lexicon import"), suffix == ".txt");
    }
    lexicon->merge(std::move(inlineLexicon));
    if (!importPath.empty()) {
        next.lexiconWire = lexicon->serialize();
        if (next.lexiconWire.size() > maxConfig) {
            throw std::invalid_argument("Merged lexicon is too large");
        }
    }
    if (c.common_dictionary) {
        const std::string path(configText(c.dictionary_path, 4096));
        if (path.empty() && !c.dictionary_override.data)
            throw std::invalid_argument("Dictionary file not found; set Dictionary path");
        auto bytes = c.dictionary_override.data
                         ? std::string(configText(c.dictionary_override, maxConfig))
                         : readWordFile(path, "Dictionary");
        next.dictionary = previous.dictionary && previous.dictionary->text == bytes
                              ? previous.dictionary
                              : std::make_shared<const Dictionary>(std::move(bytes));
    }
    if (*previous.lexicon == *lexicon) {
        next.lexicon = previous.lexicon;
    } else {
        lexicon->prepareCore();
        next.lexicon = std::move(lexicon);
    }
    next.nfd = c.nfd;
    next.mode = c.mode;
    next.macrosAuto = c.macros_auto;
    next.suggestions = c.suggestions;
    next.allowPrivateInput = c.allow_private_input;
    const bool anySuggestions = next.suggestions || std::ranges::any_of(next.profiles, [](const auto& row) {
        return row.second.suggestions.value_or(0) != 0;
    });
    if (!anySuggestions)
        next.suggestionIndex.reset();
    else if (!previous.suggestionIndex || next.dictionary != previous.dictionary ||
             next.lexicon != previous.lexicon)
        next.suggestionIndex = std::make_shared<const SuggestionIndex>(next);
    else
        next.suggestionIndex = previous.suggestionIndex;
    next.autoSegment = c.auto_segment;
    next.epoch =
        previous.epoch +
        (next.cfg != previous.cfg || next.map != previous.map || next.nfd != previous.nfd ||
         next.indexed != previous.indexed || next.lexicon != previous.lexicon ||
         next.macrosAuto != previous.macrosAuto || next.suggestions != previous.suggestions ||
         next.autoSegment != previous.autoSegment || next.dictionary != previous.dictionary);
    if (!exportPath.empty())
        exportLexicon(exportPath, next.lexicon->serialize());
    return next;
}

} // namespace td
