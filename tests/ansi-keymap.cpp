/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "keymap.hpp"
#include "ebpf/keymap-c.h"
#include "ebpf/unicode-table.h"

#include <cstdio>
#include <algorithm>
#include <fstream>
#include <iterator>
#include <cstdlib>
#include <memory>
#include <vector>
#include <xkbcommon/xkbcommon.h>
#include <xkbcommon/xkbcommon-compose.h>

namespace {
using Map = std::unique_ptr<xkb_keymap, decltype(&xkb_keymap_unref)>;
using State = std::unique_ptr<xkb_state, decltype(&xkb_state_unref)>;

[[noreturn]] void fail(const char* reason, unsigned mode = 0, uint32_t cp = 0) {
    std::fprintf(stderr, "%s: preset=%u U+%04X\n", reason, mode, cp);
    std::exit(1);
}

std::vector<uint32_t> protectedKeys() {
    std::vector<uint32_t> keys;
    for (uint32_t key = 1; key <= 83; ++key)
        keys.push_back(key);
    for (const auto key : {87U, 88U, 96U, 97U, 98U, 99U, 100U, 102U, 103U, 104U, 105U, 106U,
                           107U, 108U, 109U, 110U, 111U, 119U, 125U, 126U, 127U, 113U, 114U, 115U})
        keys.push_back(key);
    return keys;
}
}

int main(int argc, char** argv) {
    const std::unique_ptr<xkb_context, decltype(&xkb_context_unref)> ctx(xkb_context_new(XKB_CONTEXT_NO_FLAGS), xkb_context_unref);
    if (!ctx) fail("no context");
    xkb_rule_names names{};
    names.layout = "us";
    Map original(xkb_keymap_new_from_names(ctx.get(), &names, XKB_KEYMAP_COMPILE_NO_FLAGS), xkb_keymap_unref);
    if (!original) fail("cannot compile US");
    const std::unique_ptr<char, decltype(&std::free)> stock(xkb_keymap_get_as_string(original.get(), XKB_KEYMAP_FORMAT_TEXT_V1), std::free);
    const std::unique_ptr<xkb_compose_table, decltype(&xkb_compose_table_unref)> compose(
        xkb_compose_table_new_from_locale(ctx.get(), "en_US.UTF-8", XKB_COMPOSE_COMPILE_NO_FLAGS), xkb_compose_table_unref);
    const std::unique_ptr<xkb_compose_state, decltype(&xkb_compose_state_unref)> composeState(
        compose ? xkb_compose_state_new(compose.get(), XKB_COMPOSE_STATE_NO_FLAGS) : nullptr, xkb_compose_state_unref);
    if (!stock || !composeState) fail("no US keymap or compose table");

    if (argc < 2)
        fail("missing packaged keymap preset file");
    std::ifstream file(argv[1]);
    const std::string definition{std::istreambuf_iterator<char>(file), {}};
    const auto definitions = td::parseKeymapPresets(definition);
    if (!definitions)
        fail("packaged presets failed to parse");
    const auto find = [&](std::string_view name) -> const td::KeymapPreset* {
        const auto it = std::ranges::find(*definitions, name, &td::KeymapPreset::name);
        if (it == definitions->end())
            fail("packaged preset is missing");
        return &*it;
    };
    const auto* ansi24 = find("ansi24");
    const auto* extended = find("extended");
    if (!extended->appendUnicode)
        fail("Extended lacks its declared Unicode repertoire");
    if (td::parseKeymapPresets(definition + "\n[ansi24]\nkey 16 letter8 q Q U1E00 - - - - -\n") ||
        td::parseKeymapPresets(definition + "\nkey 410 dead4 abreve Abreve broken! U0300\n"))
        fail("invalid or duplicate preset input accepted");

    if (argc == 3) {
        const auto* preset = find(argv[2]);
        const auto map = td::buildKeymapOverlay(stock.get(), std::span(&preset, 1));
        if (map.text.empty()) fail("cannot export preset");
        std::fputs(map.text.c_str(), stdout);
        return 0;
    }

    xkb_rule_names altGrNames = names;
    altGrNames.options = "lv3:ralt_switch";
    Map altGr(xkb_keymap_new_from_names(ctx.get(), &altGrNames, XKB_KEYMAP_COMPILE_NO_FLAGS), xkb_keymap_unref);
    if (!altGr)
        fail("cannot compile US with Right Alt as Level3");
    const std::unique_ptr<char, decltype(&std::free)> altGrText(
        xkb_keymap_get_as_string(altGr.get(), XKB_KEYMAP_FORMAT_TEXT_V1), std::free);
    if (!altGrText || !td::buildKeymapOverlay(altGrText.get(), std::span(&ansi24, 1)).text.empty())
        fail("ANSI24 did not refuse a physical Level3 binding");

    for (unsigned presets = 0; presets < 8; ++presets) {
        std::vector<const td::KeymapPreset*> active;
        if (presets & 1U) active.push_back(ansi24);
        if (presets & 2U) active.push_back(find("compact"));
        if (presets & 4U) active.push_back(find("dead8"));
        const auto map = active.empty() ? td::ComposeKeymap{.text = stock.get(), .keys = {}}
                                        : td::buildKeymapOverlay(stock.get(), active);
        if (map.text.empty()) fail("preset could not be built", presets);
        for (const bool appendExtended : {false, true}) {
            if (presets == 0 && !appendExtended)
                continue;
            char* raw = nullptr;
            size_t length = 0;
            uint32_t base = 0;
            if (appendExtended && td_keymap_add_unicode(map.text.data(), map.text.size(), &raw, &length, &base) != 0)
                fail("Extended append failed", presets);
            const std::string text = appendExtended ? std::string(raw, length) : map.text;
            std::free(raw);
            Map compiled(xkb_keymap_new_from_string(ctx.get(), text.c_str(), XKB_KEYMAP_FORMAT_TEXT_V1,
                                                  XKB_KEYMAP_COMPILE_NO_FLAGS), xkb_keymap_unref);
            if (!compiled) fail("preset did not compile", presets);
            State oldState(xkb_state_new(original.get()), xkb_state_unref);
            State newState(xkb_state_new(compiled.get()), xkb_state_unref);
            if (!oldState || !newState) fail("no XKB state", presets);
            // Do not turn on L3/L5 themselves when comparing ordinary ANSI typing.
            for (uint32_t flags = 0; flags < 64; ++flags) {
                const uint32_t depressed = ((flags & 1U) ? 1U : 0U) |
                    ((flags & 2U) ? 4U : 0U) | ((flags & 4U) ? 8U : 0U) |
                    ((flags & 8U) ? 64U : 0U);
                const uint32_t locked = ((flags & 16U) ? 2U : 0U) | ((flags & 32U) ? 16U : 0U);
                xkb_state_update_mask(oldState.get(), depressed, 0, locked, 0, 0, 0);
                xkb_state_update_mask(newState.get(), depressed, 0, locked, 0, 0, 0);
                for (const auto key : protectedKeys()) {
                    if (xkb_state_key_get_one_sym(oldState.get(), key + 8) !=
                        xkb_state_key_get_one_sym(newState.get(), key + 8))
                        fail("protected ANSI or volume key changed", presets, key);
                    constexpr auto ordinary = 0xffU & ~((1U << 5U) | (1U << 7U));
                    if ((xkb_state_key_get_consumed_mods2(oldState.get(), key + 8, XKB_CONSUMED_MODE_XKB) & ordinary) !=
                        (xkb_state_key_get_consumed_mods2(newState.get(), key + 8, XKB_CONSUMED_MODE_XKB) & ordinary))
                        fail("ordinary ANSI modifiers changed", presets, key);
                }
            }
            auto emit = [&](const td::ComposeKey& key) {
                xkb_state_update_mask(newState.get(), key.mods, 0, 0, 0, 0, 0);
                return xkb_state_key_get_one_sym(newState.get(), key.keycode + 8);
            };
            for (size_t i = 0; i < TD_EBPF_UNICODE_COUNT; ++i) {
                const auto cp = td_ebpf_unicode_codepoints[i];
                if (appendExtended &&
                    xkb_keysym_to_utf32(emit({base + static_cast<uint32_t>(i) - 8U, 0})) != cp)
                    fail("Extended emitted a different codepoint", presets, cp);
                if (const auto it = map.keys.find(cp); it != map.keys.end()) {
                    if (xkb_keysym_to_utf32(emit(it->second)) != cp)
                        fail("direct route emitted a different codepoint", presets, cp);
                } else if (presets & 3U) {
                    fail("direct route missing a codepoint", presets, cp);
                } else if (presets & 4U) {
                    const char32_t letter = cp;
                    std::vector<uint32_t> symbols;
                    if (!td::composeKeysyms(std::u32string_view(&letter, 1), symbols) || symbols.empty())
                        fail("Dead8 cannot plan key sequence", presets, cp);
                    xkb_compose_state_reset(composeState.get());
                    for (const auto symbol : symbols) {
                        const auto slot = map.keys.find(td::composeSymbolScalar(symbol));
                        if (slot == map.keys.end()) {
                            std::fprintf(stderr, "missing keysym %x scalar %x\n", symbol, td::composeSymbolScalar(symbol));
                            fail("Dead8 missing slot", presets, cp);
                        }
                        xkb_compose_state_feed(composeState.get(), emit(slot->second));
                    }
                    if (xkb_compose_state_get_status(composeState.get()) != XKB_COMPOSE_COMPOSED ||
                        xkb_keysym_to_utf32(xkb_compose_state_get_one_sym(composeState.get())) != cp)
                        fail("Dead8 emits incorrect composition", presets, cp);
                }
            }
        }
    }
}
