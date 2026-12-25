/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "localized_option.hpp"
#include <fcitx-config/enum.h>
#include <vector>

namespace td::config {
inline constexpr auto customKeymapPath = "custom-keymap";
inline constexpr auto customKeymapUri = "fcitx://config/addon/trongdong/custom-keymap";

enum class KeyAction {
    ClearTone,
    Acute,
    Grave,
    Hook,
    Tilde,
    Dot,
    Circumflex,
    Breve,
    Horn,
    Stroke,
    Replace
};
FCITX_CONFIG_ENUM_NAME(KeyAction, "Remove tone", "Acute", "Grave", "Hook above", "Tilde",
                       "Dot below", "Circumflex", "Breve", "Horn", "Barred d", "Replace letter")

// Enum indices are mapped explicitly when producing a core rule.
enum class RuleLetter { A, Abreve, Acirc, E, Ecirc, I, O, Ocirc, Ohorn, U, Uhorn, Y, D };
FCITX_CONFIG_ENUM_NAME(RuleLetter, "a", "ă", "â", "e", "ê", "i", "o", "ô", "ơ", "u", "ư", "y", "đ")
enum class RuleInput { A, Abreve, Acirc, E, Ecirc, I, O, Ocirc, Ohorn, U, Uhorn, Y, D, HornPair };
FCITX_CONFIG_ENUM_NAME(RuleInput, "a", "ă", "â", "e", "ê", "i", "o", "ô", "ơ", "u", "ư", "y", "d",
                       "uo pair")

using PressKeyOption =
    LocalizedOption<fcitx::Option<fcitx::Key, fcitx::KeyConstrain,
                                  fcitx::DefaultMarshaller<fcitx::Key>, fcitx::ToolTipAnnotation>>;

FCITX_CONFIGURATION(
    CustomBinding,
    PressKeyOption key{this,
                       "Key",
                       "Key",
                       fcitx::Key{},
                       fcitx::KeyConstrain{fcitx::KeyConstrainFlag::AllowModifierLess},
                       {},
                       fcitx::ToolTipAnnotation{"Press a letter, number, or punctuation key."}};
    TooltipEnum<KeyAction> action{
        this,
        "Action",
        "Action",
        KeyAction::Acute,
        {},
        {},
        EnumTooltip{"Choose what this key does. From and To are used only for Replace letter."}};
    TooltipEnum<RuleInput> from{
        this, "From", "From", RuleInput::A, {}, {}, EnumTooltip{"Used only for Replace letter."}};
    TooltipEnum<RuleLetter> to{this,
                               "To",
                               "To",
                               RuleLetter::Acirc,
                               {},
                               {},
                               EnumTooltip{"Used only for Replace letter."}};);

FCITX_CONFIGURATION(
    CustomKeymapSettings,
    OptionWithAnnotation<std::vector<CustomBinding>, fcitx::ListDisplayOptionAnnotation> bindings{
        this, "Bindings", "Key bindings", {}, {}, {}, fcitx::ListDisplayOptionAnnotation{"Key"}};);

std::string packCustomBindings(const std::vector<CustomBinding>&);
} // namespace td::config
