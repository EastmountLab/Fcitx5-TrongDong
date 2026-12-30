/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "routes.hpp"
#include "auto-keymap/codec-inventory.h"
#include "device.hpp"

#include <algorithm>
#include <memory>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace td::uinput {
Routes findRoutes(xkb_keymap* map, std::optional<uint32_t> group, Codec codec) {
    const auto* inventory = td_codec_inventory(static_cast<uint8_t>(codec));
    if (!inventory || inventory->count == 0U)
        return {};
    const auto groups = map ? xkb_keymap_num_layouts(map) : 0U;
    if (!groups || (groups > 1 && !group) || group.value_or(0) >= groups)
        return {};
    Routes result;
    const uint32_t selected = group.value_or(0);
    // Each mask is constructed through real evdev modifier presses, not by
    // assuming the compositor interprets Mod3/Mod5 as level selectors.
    for (uint8_t mods :
         std::array<uint8_t, 8>{0, Shift, Level3, Level5, Shift | Level3, Shift | Level5,
                                Level3 | Level5, Shift | Level3 | Level5}) {
        const std::unique_ptr<xkb_state, decltype(&xkb_state_unref)> state(xkb_state_new(map),
                                                                           xkb_state_unref);
        if (!state)
            return {};
        xkb_state_update_mask(state.get(), 0, 0, 0, 0, 0, selected);
        if (mods == 0 &&
            xkb_state_key_get_one_sym(state.get(), KEY_BACKSPACE + 8) != XKB_KEY_BackSpace)
            return {};
        for (size_t i = 0; i < modifierKeys.size(); ++i)
            if (mods & (1U << i))
                xkb_state_update_key(state.get(), modifierKeys[i] + 8, XKB_KEY_DOWN);
        if (xkb_state_serialize_layout(state.get(), XKB_STATE_LAYOUT_EFFECTIVE) != selected ||
            xkb_state_serialize_mods(state.get(),
                                     static_cast<xkb_state_component>(XKB_STATE_MODS_LOCKED |
                                                                      XKB_STATE_MODS_LATCHED)) != 0)
            continue;
        for (uint16_t key = KEY_1; key <= KEY_MAX; ++key) {
            if (!textKey(key))
                continue;
            const auto cp = xkb_state_key_get_utf32(state.get(), key + 8);
            if (cp != 0 && td_codec_inventory_index(static_cast<uint8_t>(codec), cp) >= 0)
                result.try_emplace(cp, Chord{key, mods});
        }
    }
    if (result.size() != inventory->count)
        return {};
    return result;
}
Routes findRoutes(std::string_view text, std::optional<uint32_t> group, Codec codec) {
    if (text.empty())
        return {};
    const std::unique_ptr<xkb_context, decltype(&xkb_context_unref)> context(
        xkb_context_new(XKB_CONTEXT_NO_DEFAULT_INCLUDES), xkb_context_unref);
    if (!context)
        return {};
    const std::unique_ptr<xkb_keymap, decltype(&xkb_keymap_unref)> map(
        xkb_keymap_new_from_buffer(context.get(), text.data(), text.size(),
                                   XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS),
        xkb_keymap_unref);
    return findRoutes(map.get(), group, codec);
}
bool matchesPhysicalPress(const Routes& routes, char32_t cp, uint32_t xkbCode, bool shift) {
    const auto pos = routes.find(cp);
    return pos != routes.end() && static_cast<uint32_t>(pos->second.key) + 8U == xkbCode &&
           pos->second.mods == (shift ? Shift : 0);
}
} // namespace td::uinput
