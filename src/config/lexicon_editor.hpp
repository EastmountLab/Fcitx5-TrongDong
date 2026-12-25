/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "localized_option.hpp"
#include <fcitx-config/enum.h>
#include <string_view>
#include <vector>

namespace td::config {
inline constexpr auto lexiconEditorPath = "lexicon";
inline constexpr auto lexiconEditorUri = "fcitx://config/addon/trongdong/lexicon";

enum class LexiconKind { Macro, Explicit, Accept, KeepRaw };
FCITX_CONFIG_ENUM_NAME(LexiconKind, "Automatic expansion", "Expand on shortcut", "Accept word",
                       "Keep original keys")

FCITX_CONFIGURATION(LexiconEntry,
                    OptionWithAnnotation<LexiconKind, fcitx::EnumAnnotation> kind{
                        this, "Kind", "Entry type", LexiconKind::Macro};
                    Option<std::string> word{this, "Word", "Word or abbreviation", ""};
                    TooltipOption<std::string> expansion{
                        this,
                        "Expansion",
                        "Replacement text",
                        "",
                        {},
                        {},
                        fcitx::ToolTipAnnotation{"Used only for abbreviations."}};);

FCITX_CONFIGURATION(
    LexiconEditorSettings,
    OptionWithAnnotation<std::vector<LexiconEntry>, fcitx::ListDisplayOptionAnnotation> entries{
        this,
        "Entries",
        "Macros and word rules",
        {},
        {},
        {},
        fcitx::ListDisplayOptionAnnotation{"Word"}};);

std::vector<LexiconEntry> lexiconEditorRows(std::string_view);
std::vector<std::string> lexiconOptionRows(const std::vector<LexiconEntry>&);
} // namespace td::config
