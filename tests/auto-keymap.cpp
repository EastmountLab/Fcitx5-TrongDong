/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "auto-keymap.hpp"
#include "ebpf/keymap-c.h"
#include "ebpf/unicode-table.h"
#include <xkbcommon/xkbcommon.h>

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <memory>

static std::string stock(const char* layout, const char* variant) {
    using Context = std::unique_ptr<xkb_context, decltype(&xkb_context_unref)>;
    using Keymap = std::unique_ptr<xkb_keymap, decltype(&xkb_keymap_unref)>;
    Context context(xkb_context_new(XKB_CONTEXT_NO_ENVIRONMENT_NAMES), xkb_context_unref);
    const xkb_rule_names names{"evdev", "pc105", layout, variant, ""};
    Keymap map(xkb_keymap_new_from_names(context.get(), &names, XKB_KEYMAP_COMPILE_NO_FLAGS),
               xkb_keymap_unref);
    if (!map)
        return {};
    const std::unique_ptr<char, decltype(&std::free)> text(
        xkb_keymap_get_as_string(map.get(), XKB_KEYMAP_FORMAT_TEXT_V1), std::free);
    return text ? std::string(text.get()) : std::string{};
}

int main(int argc, char** argv) {
    if (argc == 5 && std::string_view(argv[1]) == "--dump") {
        const auto map = td::buildAutoKeymap(stock(argv[2], argv[3]));
        if (map.keys.size() != TD_EBPF_UNICODE_COUNT)
            return 1;
        std::ofstream xkb(std::string(argv[4]) + ".xkb");
        xkb << map.text;
        for (const auto& [cp, key] : map.keys)
            std::cout << cp << ' ' << key.keycode << ' ' << key.mods << '\n';
        return !xkb;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--wayland") {
        const auto map = td::buildAutoKeymap(td::queryWaylandKeymap());
        if (map.keys.size() != TD_EBPF_UNICODE_COUNT)
            return 1;
        std::cout << map.text;
        return 0;
    }
    if (!td::buildAutoKeymap("unusable input").text.empty())
        return 1;
    const auto original = stock("us", "");
    const auto multipleGroups = stock("us,de", "");
    if (original.empty() || multipleGroups.empty()) {
        std::cerr << "SKIP: missing stock XKB fixture us or us,de\n";
        return 77;
    }
    if (!td::buildAutoKeymap(multipleGroups).text.empty())
        return 1;
    char* raw = nullptr;
    size_t length = 0;
    uint32_t base = 0;
    if (td_keymap_add_unicode(original.data(), original.size(), &raw, &length, &base) != 0)
        return 1;
    const std::unique_ptr<char, decltype(&std::free)> extended(raw, std::free);
    const std::unique_ptr<xkb_context, decltype(&xkb_context_unref)> context(
        xkb_context_new(XKB_CONTEXT_NO_ENVIRONMENT_NAMES), xkb_context_unref);
    const std::unique_ptr<xkb_keymap, decltype(&xkb_keymap_unref)> extendedMap(
        xkb_keymap_new_from_buffer(context.get(), extended.get(), length, XKB_KEYMAP_FORMAT_TEXT_V1,
                                   XKB_KEYMAP_COMPILE_NO_FLAGS),
        xkb_keymap_unref);
    if (!extendedMap || base < 256U)
        return 1;
    for (unsigned i = 0; i < TD_EBPF_UNICODE_COUNT; ++i) {
        const xkb_keysym_t* syms = nullptr;
        if (xkb_keymap_key_get_syms_by_level(extendedMap.get(), base + i, 0, 0, &syms) != 1 ||
            xkb_keysym_to_utf32(syms[0]) != td_ebpf_unicode_codepoints[i])
            return 1;
    }
    for (const auto& [layout, variant] :
         {std::pair{"us", ""}, std::pair{"de", "neo"}, std::pair{"ara", "basic_ext"}}) {
        const auto input = stock(layout, variant);
        if (input.empty()) {
            std::cerr << "SKIP: missing stock XKB fixture " << layout << '\n';
            return 77;
        }
        const auto map = td::buildAutoKeymap(input);
        if (map.text.empty() || map.keys.size() != TD_EBPF_UNICODE_COUNT) {
            std::cerr << "no Auto map: " << layout << '/' << variant << '\n';
            return 1;
        }
        for (const auto cp : td_ebpf_unicode_codepoints) {
            if (!map.keys.contains(cp) || map.keys.at(cp).mods > 255)
                return 1;
            const auto code = map.keys.at(cp).keycode;
            if (code == 120U || code == 204U)
                return 1;
        }
    }
}
