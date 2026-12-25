/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "localized_option.hpp"
#include "policy/dictionary.hpp"

namespace td::config {
inline constexpr auto dictionaryEditorPath = "dictionary";
inline constexpr auto dictionaryEditorUri = "fcitx://config/addon/trongdong/dictionary";

inline constexpr auto dictionaryAddPath = "dictionary-add";
inline constexpr auto dictionaryAddUri = "fcitx://config/addon/trongdong/dictionary-add";
inline constexpr auto dictionaryGuiUri = "fcitx://config/addon/trongdong/dictionary-gui";
inline constexpr auto dictionaryModelPath = "dictionary-model";
inline constexpr std::size_t dictionaryPageSize = 100;

class DictionaryPageOption : public Option<std::string> {
  public:
    explicit DictionaryPageOption(fcitx::Configuration* parent)
        : td::config::Option<std::string>(parent, "Page", "Dictionary page", "1") {}
    void dumpDescription(fcitx::RawConfig&) const override;

    std::size_t count = 1;
    std::string prefix;
    ui::Language language = ui::schemaLanguage();
};

FCITX_CONFIGURATION(
    DictionaryPageSettings,
    TooltipOption<std::vector<std::string>> words{
        this,
        "Words",
        "Dictionary words",
        {},
        {},
        {},
        fcitx::ToolTipAnnotation{
            "Add, edit, or remove words. Saving does not edit the source file."}};);

FCITX_CONFIGURATION(
    DictionaryAddSettings, Option<std::string> word{this, "Word", "Word", ""};);

FCITX_CONFIGURATION(
    DictionaryEditorSettings,
    fcitx::SubConfigOption addWord{
        this, "AddWord", ui::translate(ui::schemaLanguage(), "Add word…"), dictionaryAddUri};
    DictionaryPageOption page{this};
    TooltipOption<bool> restoreSource{
        this,
        "RestoreSource",
        "Restore source dictionary",
        false,
        {},
        {},
        fcitx::ToolTipAnnotation{
            "Apply to discard the edited list and use the source dictionary again."}};);

FCITX_CONFIGURATION(
    DictionaryModelSettings,
    Option<std::string> text{this, "Text", "", ""};
    Option<std::string> source{this, "Source", "", ""};
    Option<std::string> language{this, "Language", "", ""};
    Option<bool> edited{this, "Edited", "", false};);

std::vector<std::string> dictionaryTextWords(std::string_view text);
std::vector<std::string> dictionaryWords(std::span<const BronzeCoreDictionaryEntry>);
std::string packDictionaryWords(const std::vector<std::string>&);
} // namespace td::config
