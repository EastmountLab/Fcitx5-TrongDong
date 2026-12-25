/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "compose-layout.hpp"

#include <algorithm>
#include <iostream>
#include <memory>
#include <set>
#include <string_view>
#include <xkbcommon/xkbcommon-compose.h>
#include <xkbcommon/xkbcommon.h>

namespace {
constexpr std::array<std::u32string_view, 24> expected{
    U"aàáảãạ", U"AÀÁẢÃẠ", U"ăằắẳẵặ", U"ĂẰẮẲẴẶ",
    U"âầấẩẫậ", U"ÂẦẤẨẪẬ", U"eèéẻẽẹ", U"EÈÉẺẼẸ",
    U"êềếểễệ", U"ÊỀẾỂỄỆ", U"iìíỉĩị", U"IÌÍỈĨỊ",
    U"oòóỏõọ", U"OÒÓỎÕỌ", U"ôồốổỗộ", U"ÔỒỐỔỖỘ",
    U"ơờớởỡợ", U"ƠỜỚỞỠỢ", U"uùúủũụ", U"UÙÚỦŨỤ",
    U"ưừứửữự", U"ƯỪỨỬỮỰ", U"yỳýỷỹỵ", U"YỲÝỶỸỴ",
};
} // namespace

int main() {
    using namespace td::compose;
    std::unique_ptr<xkb_context, decltype(&xkb_context_unref)> context(
        xkb_context_new(XKB_CONTEXT_NO_FLAGS), xkb_context_unref);
    if (!context)
        return 1;
    xkb_rule_names rmlvo{};
    rmlvo.layout = layout;
    rmlvo.variant = variant;
    std::unique_ptr<xkb_keymap, decltype(&xkb_keymap_unref)> map(
        xkb_keymap_new_from_names(context.get(), &rmlvo, XKB_KEYMAP_COMPILE_NO_FLAGS),
        xkb_keymap_unref);
    std::unique_ptr<xkb_compose_table, decltype(&xkb_compose_table_unref)> table(
        xkb_compose_table_new_from_locale(context.get(), "en_US.UTF-8",
                                          XKB_COMPOSE_COMPILE_NO_FLAGS),
        xkb_compose_table_unref);
    if (!map || !table)
        return 1;
    std::unique_ptr<xkb_compose_state, decltype(&xkb_compose_state_unref)> state(
        xkb_compose_state_new(table.get(), XKB_COMPOSE_STATE_NO_FLAGS), xkb_compose_state_unref);
    if (!state)
        return 1;

    std::set<xkb_keysym_t> reachable;
    for (auto code = xkb_keymap_min_keycode(map.get()); code <= xkb_keymap_max_keycode(map.get());
         ++code) {
        for (auto group = 0U; group < xkb_keymap_num_layouts_for_key(map.get(), code); ++group) {
            for (auto level = 0U; level < xkb_keymap_num_levels_for_key(map.get(), code, group);
                 ++level) {
                const xkb_keysym_t* syms = nullptr;
                const auto count = xkb_keymap_key_get_syms_by_level(map.get(), code, group, level,
                                                                    &syms);
                for (int i = 0; i < count; ++i)
                    reachable.insert(syms[i]);
            }
        }
    }
    for (auto ch = 0x20U; ch <= 0x7eU; ++ch) {
        if (!reachable.contains(xkb_utf32_to_keysym(ch))) {
            std::cerr << "Missing printable ASCII character from vn(us): "
                      << static_cast<char>(ch) << '\n';
            return 1;
        }
    }
    auto find = [&reachable](const char* name) {
        const auto sym = xkb_keysym_from_name(name, XKB_KEYSYM_NO_FLAGS);
        if (sym == XKB_KEY_NoSymbol || !reachable.contains(sym)) {
            std::cerr << "Missing from vn(us): " << name << '\n';
            return xkb_keysym_t{XKB_KEY_NoSymbol};
        }
        return sym;
    };
    std::set<char32_t> verified;
    for (std::size_t vowel = 0; vowel < vowels.size(); ++vowel) {
        for (std::size_t upper = 0; upper < vowels[vowel].size(); ++upper) {
            const auto base = find(vowels[vowel][upper]);
            const auto row = expected[2 * vowel + upper];
            if (base == XKB_KEY_NoSymbol || xkb_keysym_to_utf32(base) != row.front())
                return 1;
            verified.insert(row.front());
            for (std::size_t t = 0; t < tones.size(); ++t) {
                const auto tone = find(tones[t]);
                xkb_compose_state_reset(state.get());
                if (tone == XKB_KEY_NoSymbol ||
                    xkb_compose_state_feed(state.get(), tone) != XKB_COMPOSE_FEED_ACCEPTED ||
                    xkb_compose_state_get_status(state.get()) != XKB_COMPOSE_COMPOSING ||
                    xkb_compose_state_feed(state.get(), base) != XKB_COMPOSE_FEED_ACCEPTED ||
                    xkb_compose_state_get_status(state.get()) != XKB_COMPOSE_COMPOSED ||
                    xkb_keysym_to_utf32(xkb_compose_state_get_one_sym(state.get())) != row[t + 1]) {
                    std::cerr << "Wrong composition: " << tones[t] << ' ' << vowels[vowel][upper]
                              << '\n';
                    return 1;
                }
                verified.insert(row[t + 1]);
            }
        }
    }
    if (xkb_keysym_to_utf32(find(strokedD[0])) != U'đ' ||
        xkb_keysym_to_utf32(find(strokedD[1])) != U'Đ')
        return 1;
    verified.insert(U'đ');
    verified.insert(U'Đ');
    std::cout << verified.size() << " distinct Vietnamese NFC characters\n";
    return verified.size() == 146 ? 0 : 1;
}
