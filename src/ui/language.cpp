/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "language.hpp"
#include <clocale>
#include <cstdlib>
#include <optional>
#include <utility>

namespace td::ui {
namespace {
thread_local Language currentSchemaLanguage = Language::En;

std::optional<Language> fromLocale(std::string_view locale) {
    const auto code = locale.substr(0, locale.find_first_of("_-.@"));
    if (code == "vi")
        return Language::Vi;
    if (code == "en" || code == "C" || code == "POSIX")
        return Language::En;
    return std::nullopt;
}

Language systemLanguage() {
    if (const auto* preference = std::getenv("LANGUAGE")) {
        std::string_view list(preference);
        while (!list.empty()) {
            const auto end = list.find(':');
            if (const auto language = fromLocale(list.substr(0, end)))
                return *language;
            if (end == std::string_view::npos)
                break;
            list.remove_prefix(end + 1);
        }
    }
    for (const auto* key : {"LC_ALL", "LC_MESSAGES", "LANG"}) {
        if (const auto* locale = std::getenv(key); locale && *locale)
            return fromLocale(locale).value_or(Language::En);
    }
    const auto* locale = std::setlocale(LC_MESSAGES, nullptr);
    return locale ? fromLocale(locale).value_or(Language::En) : Language::En;
}

using Message = std::pair<std::string_view, std::string_view>;
constexpr Message vietnamese[] = {
#include "vi.inc"
};
} // namespace

Language resolve(Language language) {
    return language == Language::System ? systemLanguage() : language;
}

std::string translate(Language language, std::string_view message) {
    if (language == Language::Vi)
        for (const auto& [key, text] : vietnamese)
            if (key == message)
                return std::string(text);
    if (message == "En")
        return "English";
    if (message == "Vi")
        return "Tiếng Việt";
    return std::string(message);
}

Language schemaLanguage() { return currentSchemaLanguage; }

SchemaLanguageScope::SchemaLanguageScope(Language language)
    : previous_(std::exchange(currentSchemaLanguage, language)) {}
SchemaLanguageScope::~SchemaLanguageScope() { currentSchemaLanguage = previous_; }
} // namespace td::ui
