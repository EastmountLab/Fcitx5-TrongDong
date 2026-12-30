/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "auto-keymap/auto-keymap.hpp"
#include "auto-keymap/codec-inventory.h"
#include "auto-keymap/unicode-table.h"
#include "ebpf/keymap-c.h"
#include "keymap-policy.hpp"
#include "wayland-keymap-monitor.hpp"
#include <xkbcommon/xkbcommon.h>

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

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

static bool verifyExtended(const std::string& base, uint8_t codec,
                           const struct td_codec_inventory* inventory) {
    char* raw = nullptr;
    size_t length = 0;
    uint32_t first = 0;
    if (td_keymap_add_inventory(base.data(), base.size(), inventory->codepoints, inventory->count,
                                codec, &raw, &length, &first) != 0)
        return false;
    const std::unique_ptr<char, decltype(&std::free)> text(raw, std::free);
    const std::unique_ptr<xkb_context, decltype(&xkb_context_unref)> context(
        xkb_context_new(XKB_CONTEXT_NO_ENVIRONMENT_NAMES), xkb_context_unref);
    const std::unique_ptr<xkb_keymap, decltype(&xkb_keymap_unref)> map(
        xkb_keymap_new_from_buffer(context.get(), text.get(), length, XKB_KEYMAP_FORMAT_TEXT_V1,
                                   XKB_KEYMAP_COMPILE_NO_FLAGS),
        xkb_keymap_unref);
    if (!map)
        return false;
    for (uint32_t i = 0; i < inventory->count; ++i) {
        const xkb_keysym_t* syms = nullptr;
        if (xkb_keymap_key_get_syms_by_level(map.get(), first + i, 0, 0, &syms) != 1 ||
            xkb_keysym_to_utf32(syms[0]) != inventory->codepoints[i])
            return false;
    }
    // The same inventory is idempotent and returns the same base.
    char* again = nullptr;
    size_t againLength = 0;
    uint32_t againBase = 0;
    if (td_keymap_add_inventory(text.get(), length, inventory->codepoints, inventory->count, codec,
                                &again, &againLength, &againBase) != 0 ||
        againBase != first)
        return false;
    free(again);
    // A different codec/inventory must not reuse the old base.
    const auto otherCodec = static_cast<uint8_t>((codec + 1U) % TD_CODEC_COUNT);
    const auto* other = td_codec_inventory(otherCodec);
    char* mismatch = nullptr;
    size_t mismatchLength = 0;
    uint32_t mismatchBase = 0;
    if (td_keymap_add_inventory(text.get(), length, other->codepoints, other->count, otherCodec,
                                &mismatch, &mismatchLength, &mismatchBase) == 0)
        return false;
    return true;
}

static bool verifyCodecs(const std::string& base) {
    for (uint8_t codec = 0; codec < TD_CODEC_COUNT; ++codec) {
        const auto* inventory = td_codec_inventory(codec);
        if (!inventory || inventory->count == 0U || inventory->count > TD_CODEC_INVENTORY_MAX)
            return false;
        const auto map = td::buildAutoKeymap(base, static_cast<td::Codec>(codec));
        if (map.text.empty() || map.keys.size() != inventory->count)
            return false;
        for (uint32_t i = 0; i < inventory->count; ++i) {
            const auto cp = inventory->codepoints[i];
            const auto it = map.keys.find(cp);
            if (it == map.keys.end() || it->second.mods > 255U || it->second.keycode == 120U ||
                it->second.keycode == 204U)
                return false;
        }
        if (!verifyExtended(base, codec, inventory))
            return false;
    }
    return true;
}

static bool verifyCodecInventories(const std::string& base) {
    const auto unicode = td::buildAutoKeymap(base, td::Codec::Unicode);
    if (unicode.keys.size() != TD_EBPF_UNICODE_COUNT || !unicode.keys.contains(0x1EA5) ||
        !unicode.keys.contains(0x0301))
        return false;
    const auto tcvn = td::buildAutoKeymap(base, td::Codec::Tcvn3);
    if (tcvn.keys.size() != 196 || !tcvn.keys.contains(0x00B5) || !tcvn.keys.contains(0x20AC) ||
        tcvn.keys.contains(0x1EA5))
        return false;
    const auto vni = td::buildAutoKeymap(base, td::Codec::VniWindows);
    if (vni.keys.size() != 174 || !vni.keys.contains(0x00F9) || !vni.keys.contains(0x20AC) ||
        vni.keys.contains(0x1EA5))
        return false;
    const auto viscii = td::buildAutoKeymap(base, td::Codec::Viscii);
    if (viscii.keys.size() != 218 || !viscii.keys.contains(0x00E1) || viscii.keys.contains(0x1EA5))
        return false;
    const auto cp1258 = td::buildAutoKeymap(base, td::Codec::Windows1258);
    if (cp1258.keys.size() != 141 || !cp1258.keys.contains(0x00E2) ||
        !cp1258.keys.contains(0x20AC) || cp1258.keys.contains(0x1EA5))
        return false;
    const auto vps = td::buildAutoKeymap(base, td::Codec::Vps);
    if (vps.keys.size() != 212 || !vps.keys.contains(0x00E1) || !vps.keys.contains(0x20AC) ||
        vps.keys.contains(0x1EA5))
        return false;
    const auto bkhcm1 = td::buildAutoKeymap(base, td::Codec::Bkhcm1);
    if (bkhcm1.keys.size() != 217 || !bkhcm1.keys.contains(0x00BE) ||
        !bkhcm1.keys.contains(0x20AC) || bkhcm1.keys.contains(0x1EA5))
        return false;
    const auto bkhcm2 = td::buildAutoKeymap(base, td::Codec::Bkhcm2);
    if (bkhcm2.keys.size() != 172 || !bkhcm2.keys.contains(0x00F9) ||
        !bkhcm2.keys.contains(0x20AC) || bkhcm2.keys.contains(0x1EA5))
        return false;
    const auto vwfull = td::buildAutoKeymap(base, td::Codec::VietwareFull);
    if (vwfull.keys.size() != 188 || !vwfull.keys.contains(0x00A1) ||
        !vwfull.keys.contains(0x20AC) || vwfull.keys.contains(0x1EA5))
        return false;
    const auto vwx = td::buildAutoKeymap(base, td::Codec::VietwareX);
    if (vwx.keys.size() != 176 || !vwx.keys.contains(0x00E0) || !vwx.keys.contains(0x20AC) ||
        vwx.keys.contains(0x1EA5))
        return false;
    for (const auto codec : {td::Codec::Viqr, td::Codec::NcrDecimal, td::Codec::NcrHex,
                             td::Codec::CUnicode, td::Codec::CUtf8Octal}) {
        const auto map = td::buildAutoKeymap(base, codec);
        if (map.keys.size() != 95 || map.keys.contains(0x00E1) || !map.keys.contains('a'))
            return false;
    }
    return true;
}

static bool verifyRefresh(const std::string& us, const std::string& de) {
    const auto usTcvn = td::buildAutoKeymap(us, td::Codec::Tcvn3);
    const auto deTcvn = td::buildAutoKeymap(de, td::Codec::Tcvn3);
    if (usTcvn.text.empty() || deTcvn.text.empty() || usTcvn.text == deTcvn.text ||
        usTcvn.keys.size() != deTcvn.keys.size())
        return false;
    if (usTcvn.keys.at('z').keycode == deTcvn.keys.at('z').keycode)
        return false;
    const auto* inventory = td_codec_inventory(TD_CODEC_TCVN3);
    char* rawUs = nullptr;
    size_t lenUs = 0;
    uint32_t baseUs = 0;
    char* rawDe = nullptr;
    size_t lenDe = 0;
    uint32_t baseDe = 0;
    if (td_keymap_add_inventory(us.data(), us.size(), inventory->codepoints, inventory->count,
                                TD_CODEC_TCVN3, &rawUs, &lenUs, &baseUs) != 0 ||
        td_keymap_add_inventory(de.data(), de.size(), inventory->codepoints, inventory->count,
                                TD_CODEC_TCVN3, &rawDe, &lenDe, &baseDe) != 0)
        return false;
    const std::unique_ptr<char, decltype(&std::free)> usText(rawUs, std::free);
    const std::unique_ptr<char, decltype(&std::free)> deText(rawDe, std::free);
    return std::string_view(usText.get(), lenUs) != std::string_view(deText.get(), lenDe);
}

static bool verifyPolicy() {
    td::KeymapPolicy policy;
    std::vector<td::AppKeymapPolicy> apps{
        {"appA", TD_EBPF_KEYMAP_AUTO, TD_CODEC_TCVN3},
        {"appB", TD_EBPF_KEYMAP_EXTENDED, TD_CODEC_VNI_WINDOWS},
    };
    if (!policy.update(TD_EBPF_KEYMAP_AUTO, TD_CODEC_UNICODE, apps))
        return false;
    if (policy.select("appA") != std::pair<uint8_t, uint8_t>{TD_EBPF_KEYMAP_AUTO, TD_CODEC_TCVN3})
        return false;
    if (policy.select("appB") !=
        std::pair<uint8_t, uint8_t>{TD_EBPF_KEYMAP_EXTENDED, TD_CODEC_VNI_WINDOWS})
        return false;
    if (policy.select("other") !=
        std::pair<uint8_t, uint8_t>{TD_EBPF_KEYMAP_AUTO, TD_CODEC_UNICODE})
        return false;
    apps[0].codec = TD_CODEC_VISCII;
    if (!policy.update(TD_EBPF_KEYMAP_AUTO, TD_CODEC_UNICODE, apps))
        return false;
    if (policy.select("appA") != std::pair<uint8_t, uint8_t>{TD_EBPF_KEYMAP_AUTO, TD_CODEC_VISCII})
        return false;
    if (policy.update(TD_EBPF_KEYMAP_AUTO, TD_CODEC_UNICODE, apps))
        return false;
    apps[0].codec = TD_EBPF_CODEC_UNSET;
    apps[1].codec = 0xFFU;
    if (!policy.update(TD_EBPF_KEYMAP_AUTO, TD_CODEC_UNICODE, apps))
        return false;
    return policy.select("appA").second == TD_CODEC_UNICODE &&
           policy.select("appB").second == TD_CODEC_UNICODE;
}

int main(int argc, char** argv) {
    if (argc == 4 && std::string_view(argv[1]) == "--stock") {
        const auto map = stock(argv[2], argv[3]);
        if (map.empty())
            return 77;
        std::cout << map;
        return !std::cout;
    }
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
        td::WaylandKeymapMonitor monitor;
        if (!monitor.start())
            return 1;
        const auto base = monitor.take();
        if (!base)
            return 1;
        const auto map = td::buildAutoKeymap(*base);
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
    // Extended is based on the compositor snapshot too: adding its code
    // range must not change even a non-US layout's existing key levels.
    const auto german = stock("de", "");
    if (german.empty())
        return 77;
    char* rawGerman = nullptr;
    size_t germanLength = 0;
    uint32_t germanBase = 0;
    if (td_keymap_add_unicode(german.data(), german.size(), &rawGerman, &germanLength,
                              &germanBase) != 0)
        return 1;
    const std::unique_ptr<char, decltype(&std::free)> germanExtended(rawGerman, std::free);
    using KeymapPtr = std::unique_ptr<xkb_keymap, decltype(&xkb_keymap_unref)>;
    const auto load = [&](const char* data, size_t size) -> KeymapPtr {
        return {xkb_keymap_new_from_buffer(context.get(), data, size, XKB_KEYMAP_FORMAT_TEXT_V1,
                                           XKB_KEYMAP_COMPILE_NO_FLAGS),
                xkb_keymap_unref};
    };
    const auto de = load(german.data(), german.size());
    const auto ext = load(germanExtended.get(), germanLength);
    if (!de || !ext || germanBase <= xkb_keymap_max_keycode(de.get()))
        return 1;
    for (auto key = xkb_keymap_min_keycode(de.get()); key <= xkb_keymap_max_keycode(de.get());
         ++key) {
        const auto levels = xkb_keymap_num_levels_for_key(de.get(), key, 0);
        if (levels != xkb_keymap_num_levels_for_key(ext.get(), key, 0))
            return 1;
        for (xkb_level_index_t level = 0; level < levels; ++level) {
            const xkb_keysym_t *oldSyms = nullptr, *newSyms = nullptr;
            const int oldCount =
                xkb_keymap_key_get_syms_by_level(de.get(), key, 0, level, &oldSyms);
            const int newCount =
                xkb_keymap_key_get_syms_by_level(ext.get(), key, 0, level, &newSyms);
            if (oldCount != newCount)
                return 1;
            for (int i = 0; i < oldCount; ++i)
                if (oldSyms[i] != newSyms[i])
                    return 1;
        }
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
    if (!verifyCodecs(original) || !verifyCodecInventories(original) ||
        !verifyRefresh(original, german) || !verifyPolicy())
        return 1;
}
