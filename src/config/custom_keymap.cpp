/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "custom_keymap.hpp"
#include <bronzecore.h>
#include <stdexcept>
#include <unordered_set>

namespace td::config {
static_assert(static_cast<unsigned>(KeyAction::Dot) == 5);
static_assert(static_cast<unsigned>(RuleLetter::D) + 1 == BRONZECORE_D_STROKE);
static_assert(static_cast<unsigned>(RuleInput::HornPair) + 1 == 14);

std::string packCustomBindings(const std::vector<CustomBinding>& rows) {
    std::string packed;
    std::unordered_set<unsigned> triggers;
    const auto add = [&](BronzeCoreRule rule) {
        if (triggers.size() == 255 || !triggers.insert(rule & 0xfffU).second)
            throw std::invalid_argument(
                "Invalid custom rule: repeated key and source or too many rules");
        constexpr char hex[] = "0123456789ABCDEF";
        for (const unsigned shift : {12U, 8U, 4U, 0U})
            packed += hex[(rule >> shift) & 15U];
        packed += ' ';
    };
    for (const auto& row : rows) {
        const auto& key = *row.key;
        auto trigger = fcitx::Key::keySymToUnicode(key.sym());
        if (trigger >= 'A' && trigger <= 'Z')
            trigger += 'a' - 'A';
        using fcitx::KeyState;
        if (trigger < 33 || trigger > 126 ||
            key.states().testAny(fcitx::KeyStates{KeyState::Ctrl} | KeyState::Alt |
                                 KeyState::Super))
            throw std::invalid_argument(
                "Invalid custom rule: expected a printable key without Ctrl, Alt or Super");
        const auto action = *row.action;
        if (action <= KeyAction::Dot) {
            add(BRONZECORE_T(trigger, static_cast<unsigned>(action)));
            continue;
        }
        switch (action) {
        case KeyAction::Circumflex:
            add(BRONZECORE_R(trigger, BRONZECORE_A, BRONZECORE_A_CIRC));
            add(BRONZECORE_R(trigger, BRONZECORE_E, BRONZECORE_E_CIRC));
            add(BRONZECORE_R(trigger, BRONZECORE_O, BRONZECORE_O_CIRC));
            break;
        case KeyAction::Breve:
            add(BRONZECORE_R(trigger, BRONZECORE_A, BRONZECORE_A_BREVE));
            break;
        case KeyAction::Horn:
            add(BRONZECORE_H(trigger));
            add(BRONZECORE_R(trigger, BRONZECORE_O, BRONZECORE_O_HORN));
            add(BRONZECORE_R(trigger, BRONZECORE_U, BRONZECORE_U_HORN));
            break;
        case KeyAction::Stroke:
            add(BRONZECORE_R(trigger, BRONZECORE_D, BRONZECORE_D_STROKE));
            break;
        case KeyAction::Replace:
            add(BRONZECORE_R(trigger, static_cast<unsigned>(*row.from) + 1,
                             static_cast<unsigned>(*row.to) + 1));
            break;
        default:
            throw std::invalid_argument("Invalid custom rule");
        }
    }
    return packed;
}
} // namespace td::config
