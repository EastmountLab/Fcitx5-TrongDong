/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "dictionary_editor.hpp"
#include "policy/text.hpp"
#include "policy/word_file.hpp"
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <utf8proc.h>

namespace td::config {
void DictionaryPageOption::dumpDescription(fcitx::RawConfig& raw) const {
    td::config::Option<std::string>::dumpDescription(raw);
    raw.setValueByPath("IsEnum", "True");
    const auto label = ui::translate(language, "Page");
    for (std::size_t i = 0; i < count; ++i) {
        const auto index = std::to_string(i);
        const auto page = std::to_string(i + 1);
        raw.setValueByPath("Enum/" + index, page);
        raw.setValueByPath("EnumI18n/" + index, label + " " + page);
        raw.setValueByPath("SubConfigPath/" + index, std::string(dictionaryEditorUri) + prefix + page);
    }
}

std::vector<std::string> dictionaryTextWords(std::string_view text) {
    std::vector<std::string> words;
    while (!text.empty()) {
        const auto end = text.find('\n');
        words.emplace_back(text.substr(0, end));
        if (end == std::string_view::npos)
            break;
        text.remove_prefix(end + 1);
    }
    return words;
}

std::vector<std::string> dictionaryWords(std::span<const BronzeCoreDictionaryEntry> entries) {
    std::vector<std::string> words;
    words.reserve(entries.size());
    for (const auto& entry : entries)
        words.emplace_back(entry.word, entry.bytes);
    return words;
}

std::string packDictionaryWords(const std::vector<std::string>& words) {
    std::string text;
    for (const auto& word : words) {
        if (word.empty() || word.size() > BRONZECORE_U16_MAX || !td::utf8Valid(word) ||
            td::anyScalar(word, [](auto c) { return td::whitespace(c) || td::control(c); }))
            throw std::invalid_argument("Dictionary entries must be single UTF-8 words");
        const auto* raw = reinterpret_cast<const uint8_t*>(word.c_str());
        const std::unique_ptr<uint8_t, decltype(&std::free)> nfc(utf8proc_NFC(raw), &std::free);
        if (!nfc)
            throw std::invalid_argument("Dictionary entry could not be normalized");
        const std::string_view normalized(reinterpret_cast<const char*>(nfc.get()));
        if (normalized.size() > BRONZECORE_U16_MAX ||
            text.size() + normalized.size() + 1 > td::maxConfig)
            throw std::invalid_argument("Edited dictionary exceeds the size limit");
        text += normalized;
        text += '\n';
    }
    return text;
}
} // namespace td::config
