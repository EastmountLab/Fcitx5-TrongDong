/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "keymap.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <vector>
#include <string>
#include <unordered_map>
#include "bronzecore.h"

namespace td {
    namespace {

        constexpr std::string_view kSymbolsSection  = "xkb_symbols";
        constexpr std::string_view kKeycodesSection = "xkb_keycodes";

        struct Section {
            size_t             begin = std::string_view::npos; // first byte after the header line
            size_t             end   = std::string_view::npos; // start of the closing "};" line
            [[nodiscard]] bool valid() const {
                return begin != std::string_view::npos && end != std::string_view::npos;
            }
        };

        Section findSection(std::string_view text, std::string_view name) {
            size_t pos = 0;
            while (pos < text.size()) {
                const size_t lineEnd = text.find('\n', pos);
                const size_t end     = lineEnd == std::string_view::npos ? text.size() : lineEnd;
                if (text.substr(pos, end - pos).starts_with(name)) {
                    size_t cursor = end + 1;
                    while (cursor < text.size()) {
                        const size_t next = text.find('\n', cursor);
                        const size_t stop = next == std::string_view::npos ? text.size() : next;
                        if (text.substr(cursor, stop - cursor).starts_with("};"))
                            return {.begin = end + 1, .end = cursor};
                        cursor = stop + 1;
                    }
                    return {};
                }
                pos = end + 1;
            }
            return {};
        }

        // Reads "<NAME>" at `pos`; returns the name and advances past '>'.
        bool readKeyName(std::string_view text, size_t& pos, std::string_view& name) {
            if (pos >= text.size() || text[pos] != '<')
                return false;
            const size_t close = text.find('>', pos + 1);
            if (close == std::string_view::npos)
                return false;
            name = text.substr(pos + 1, close - pos - 1);
            pos  = close + 1;
            return !name.empty();
        }

        // "<NAME> = N;" entries of xkb_keycodes, in file order.
        std::vector<std::pair<std::string_view, uint32_t>> keycodeDeclarations(std::string_view text, const Section& section) {
            std::vector<std::pair<std::string_view, uint32_t>> result;
            size_t                                             pos = section.begin;
            while (pos < section.end) {
                const size_t open = text.find('<', pos);
                if (open == std::string_view::npos || open >= section.end)
                    break;
                pos = open;
                std::string_view name;
                if (!readKeyName(text, pos, name)) {
                    ++pos;
                    continue;
                }
                while (pos < section.end && (text[pos] == ' ' || text[pos] == '\t'))
                    ++pos;
                if (pos >= section.end || text[pos] != '=')
                    continue;
                ++pos;
                while (pos < section.end && (text[pos] == ' ' || text[pos] == '\t'))
                    ++pos;
                uint32_t value  = 0;
                bool     digits = false;
                while (pos < section.end && text[pos] >= '0' && text[pos] <= '9') {
                    value  = (value * 10U) + static_cast<uint32_t>(text[pos] - '0');
                    digits = true;
                    ++pos;
                }
                if (digits)
                    result.emplace_back(name, value);
            }
            return result;
        }

        // Key names that already type something in xkb_symbols. A binding that
        // only holds NoSymbol types nothing, so the keycode is still free.
        std::vector<std::string_view> boundKeyNames(std::string_view text, const Section& section) {
            std::vector<std::string_view> result;
            size_t                        pos = section.begin;
            while (pos < section.end) {
                const size_t key = text.find("key", pos);
                if (key == std::string_view::npos || key >= section.end)
                    break;
                size_t cursor = key + 3;
                while (cursor < section.end && (text[cursor] == ' ' || text[cursor] == '\t'))
                    ++cursor;
                std::string_view name;
                if (cursor < section.end && text[cursor] == '<' && readKeyName(text, cursor, name)) {
                    const size_t open = text.find('[', cursor);
                    const size_t shut = open == std::string_view::npos ? std::string_view::npos : text.find(']', open);
                    if (open != std::string_view::npos && shut != std::string_view::npos && shut < section.end) {
                        std::string_view symbols = text.substr(open + 1, shut - open - 1);
                        while (!symbols.empty() && (symbols.front() == ' ' || symbols.front() == '\t'))
                            symbols.remove_prefix(1);
                        while (!symbols.empty() && (symbols.back() == ' ' || symbols.back() == '\t'))
                            symbols.remove_suffix(1);
                        if (!symbols.empty() && symbols != "NoSymbol")
                            result.push_back(name);
                    }
                }
                pos = cursor;
            }
            return result;
        }

        // Keycodes the keymap declares but never binds. The evdev range is
        // preferred because compositors reserve it for text input, but a real
        // keymap may bind most of it (249..255 carry media keys), so the rest
        // of the declared range is used as well.
        std::vector<std::pair<std::string_view, uint32_t>> freeKeycodes(std::string_view text) {
            const Section keycodes = findSection(text, kKeycodesSection);
            const Section symbols  = findSection(text, kSymbolsSection);
            if (!keycodes.valid() || !symbols.valid())
                return {};
            const auto                                         declarations = keycodeDeclarations(text, keycodes);
            const auto                                         bound        = boundKeyNames(text, symbols);
            std::vector<std::pair<std::string_view, uint32_t>> free;
            for (const auto& [name, value] : declarations) {
                if (std::ranges::find(bound, name) != bound.end())
                    continue;
                free.emplace_back(name, value);
            }
            std::ranges::sort(free, [](const auto& left, const auto& right) {
                const bool leftSpare  = left.second >= kEbpfKeymapFirstKeycode && left.second <= kEbpfKeymapLastKeycode;
                const bool rightSpare = right.second >= kEbpfKeymapFirstKeycode && right.second <= kEbpfKeymapLastKeycode;
                if (leftSpare != rightSpare)
                    return leftSpare;
                return left.second < right.second;
            });
            return free;
        }

        std::string keysymName(uint32_t codepoint) {
            std::array<char, 16> name{};
            std::snprintf(name.data(), name.size(), "U%04X", codepoint);
            return name.data();
        }

    } // namespace

    uint32_t ebpfKeycodeFor(const EbpfKeymap& keymap, uint32_t codepoint) {
        for (size_t i = 0; i < keymap.count; ++i)  // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index)
            if (keymap.codepoints[i] == codepoint) // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index)
                return keymap.keycodes[i];         // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index)
        return 0;
    }

    bool validateKeymap(std::string_view text) {
        void* library = dlopen("libxkbcommon.so.0", RTLD_NOW | RTLD_LOCAL);
        if (library == nullptr)
            return true; // validation is best effort, not a dependency
        using NewContext        = void* (*)(int);
        using NewKeymap         = void* (*)(void*, const char*, int, int);
        using Unref             = void (*)(void*);
        const auto contextNew   = reinterpret_cast<NewContext>(dlsym(library, "xkb_context_new"));
        const auto keymapNew    = reinterpret_cast<NewKeymap>(dlsym(library, "xkb_keymap_new_from_string"));
        const auto keymapUnref  = reinterpret_cast<Unref>(dlsym(library, "xkb_keymap_unref"));
        const auto contextUnref = reinterpret_cast<Unref>(dlsym(library, "xkb_context_unref"));
        if ((contextNew == nullptr) || (keymapNew == nullptr) || (keymapUnref == nullptr) || (contextUnref == nullptr)) {
            dlclose(library);
            return true;
        }
        bool  valid   = true;
        void* context = contextNew(0);
        if (context != nullptr) {
            const std::string copy(text);
            void*             keymap = keymapNew(context, copy.c_str(), 1 /* XKB_KEYMAP_FORMAT_TEXT_V1 */, 0);
            valid                    = keymap != nullptr;
            if (keymap != nullptr)
                keymapUnref(keymap);
            contextUnref(context);
        }
        dlclose(library);
        return valid;
    }

    std::string generateDefaultKeymap() {
        void* library = dlopen("libxkbcommon.so.0", RTLD_NOW | RTLD_LOCAL);
        if (library == nullptr)
            return {};
        using NewContext        = void* (*)(int);
        using NewKeymap         = void* (*)(void*, const void*, int);
        using GetString         = char* (*)(void*, int);
        using Unref             = void (*)(void*);
        const auto contextNew   = reinterpret_cast<NewContext>(dlsym(library, "xkb_context_new"));
        const auto keymapNew    = reinterpret_cast<NewKeymap>(dlsym(library, "xkb_keymap_new_from_names"));
        const auto getString    = reinterpret_cast<GetString>(dlsym(library, "xkb_keymap_get_as_string"));
        const auto keymapUnref  = reinterpret_cast<Unref>(dlsym(library, "xkb_keymap_unref"));
        const auto contextUnref = reinterpret_cast<Unref>(dlsym(library, "xkb_context_unref"));
        if ((contextNew == nullptr) || (keymapNew == nullptr) || (getString == nullptr) || (keymapUnref == nullptr) || (contextUnref == nullptr)) {
            dlclose(library);
            return {};
        }
        struct RuleNames {
            const char* rules;
            const char* model;
            const char* layout;
            const char* variant;
            const char* options;
        };
        const RuleNames names{
            .rules   = std::getenv("XKB_DEFAULT_RULES"),
            .model   = std::getenv("XKB_DEFAULT_MODEL"),
            .layout  = std::getenv("XKB_DEFAULT_LAYOUT"),
            .variant = std::getenv("XKB_DEFAULT_VARIANT"),
            .options = std::getenv("XKB_DEFAULT_OPTIONS"),
        };
        std::string result;
        void*       context = contextNew(0);
        if (context != nullptr) {
            void* keymap = keymapNew(context, &names, 0);
            if (keymap != nullptr) {
                char* text = getString(keymap, 1 /* XKB_KEYMAP_FORMAT_TEXT_V1 */);
                if (text != nullptr) {
                    result.assign(text);
                    std::free(text);
                }
                keymapUnref(keymap);
            }
            contextUnref(context);
        }
        dlclose(library);
        return result;
    }

    std::optional<EbpfKeymap> buildUnicodeKeymap(std::string_view original, std::span<const uint32_t> codepoints) {
        const Section symbols = findSection(original, kSymbolsSection);
        if (!symbols.valid())
            return std::nullopt;

        const auto free = freeKeycodes(original);
        if (free.empty())
            return std::nullopt;

        EbpfKeymap  result;
        std::string additions;
        for (const uint32_t codepoint : codepoints) {
            if (codepoint == 0 || codepoint > 0x10FFFFU || result.count == kEbpfKeymapSlots)
                continue;
            if (ebpfKeycodeFor(result, codepoint) != 0)
                continue;
            if (result.count >= free.size())
                break;
            const auto& [name, keycode]     = free[result.count];
            result.keycodes[result.count]   = keycode;   // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index)
            result.codepoints[result.count] = codepoint; // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index)
            ++result.count;
            additions += "\tkey <" + std::string(name) + "> { [ " + keysymName(codepoint) + " ] };\n";
        }
        if (result.count == 0)
            return std::nullopt;

        std::string text(original);
        text.insert(symbols.end, additions);

        // Reject only when the edit broke a keymap that compiled before: a
        // host without xkb data cannot compile either version, and that must
        // not disable the backend.
        if (validateKeymap(original) && !validateKeymap(text))
            return std::nullopt;
        result.text = std::move(text);
        return result;
    }

} // namespace td

namespace td {
namespace {
struct XkbComposeApi {
    void* library = nullptr;
    void* (*contextNew)(int) = nullptr;
    void (*contextUnref)(void*) = nullptr;
    void* (*keymapNewFromNames)(void*, const void*, int) = nullptr;
    void* (*keymapNewFromString)(void*, const char*, int, int) = nullptr;
    void (*keymapUnref)(void*) = nullptr;
    char* (*getString)(void*, int) = nullptr;
    uint32_t (*minKeycode)(void*) = nullptr;
    uint32_t (*maxKeycode)(void*) = nullptr;
    uint32_t (*numLayouts)(void*, uint32_t) = nullptr;
    uint32_t (*numLevels)(void*, uint32_t, uint32_t) = nullptr;
    int (*getSyms)(void*, uint32_t, uint32_t, uint32_t, const uint32_t**) = nullptr;
    int (*getMods)(void*, uint32_t, uint32_t, uint32_t, uint32_t*, size_t) = nullptr;
    ~XkbComposeApi() { if (library) dlclose(library); }
};
const XkbComposeApi& xkbComposeApi() {
    static XkbComposeApi api = [] {
        XkbComposeApi a;
        a.library = dlopen("libxkbcommon.so.0", RTLD_NOW | RTLD_LOCAL);
        if (!a.library) return a;
        a.contextNew = reinterpret_cast<void* (*)(int)>(dlsym(a.library, "xkb_context_new"));
        a.contextUnref = reinterpret_cast<void (*)(void*)>(dlsym(a.library, "xkb_context_unref"));
        a.keymapNewFromNames = reinterpret_cast<void* (*)(void*, const void*, int)>(dlsym(a.library, "xkb_keymap_new_from_names"));
        a.keymapNewFromString = reinterpret_cast<void* (*)(void*, const char*, int, int)>(dlsym(a.library, "xkb_keymap_new_from_string"));
        a.keymapUnref = reinterpret_cast<void (*)(void*)>(dlsym(a.library, "xkb_keymap_unref"));
        a.getString = reinterpret_cast<char* (*)(void*, int)>(dlsym(a.library, "xkb_keymap_get_as_string"));
        a.minKeycode = reinterpret_cast<uint32_t (*)(void*)>(dlsym(a.library, "xkb_keymap_min_keycode"));
        a.maxKeycode = reinterpret_cast<uint32_t (*)(void*)>(dlsym(a.library, "xkb_keymap_max_keycode"));
        a.numLayouts = reinterpret_cast<uint32_t (*)(void*, uint32_t)>(dlsym(a.library, "xkb_keymap_num_layouts_for_key"));
        a.numLevels = reinterpret_cast<uint32_t (*)(void*, uint32_t, uint32_t)>(dlsym(a.library, "xkb_keymap_num_levels_for_key"));
        a.getSyms = reinterpret_cast<int (*)(void*, uint32_t, uint32_t, uint32_t, const uint32_t**)>(dlsym(a.library, "xkb_keymap_key_get_syms_by_level"));
        a.getMods = reinterpret_cast<int (*)(void*, uint32_t, uint32_t, uint32_t, uint32_t*, size_t)>(dlsym(a.library, "xkb_keymap_key_get_mods_for_level"));
        if (!a.contextNew || !a.contextUnref || !a.keymapNewFromNames || !a.keymapUnref || !a.getString || !a.minKeycode || !a.maxKeycode || !a.numLayouts || !a.numLevels || !a.getSyms || !a.getMods) {
            dlclose(a.library);
            a.library = nullptr;
        }
        return a;
    }();
    return api;
}
int popcount32(uint32_t value) {
    int count = 0;
    while (value) { count += (int)(value & 1U); value >>= 1U; }
    return count;
}
void appendUtf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) out.push_back((char)cp);
    else if (cp < 0x800) { out.push_back((char)(0xC0 | (cp >> 6))); out.push_back((char)(0x80 | (cp & 0x3F))); }
    else if (cp < 0x10000) { out.push_back((char)(0xE0 | (cp >> 12))); out.push_back((char)(0x80 | ((cp >> 6) & 0x3F))); out.push_back((char)(0x80 | (cp & 0x3F))); }
    else { out.push_back((char)(0xF0 | (cp >> 18))); out.push_back((char)(0x80 | ((cp >> 12) & 0x3F))); out.push_back((char)(0x80 | ((cp >> 6) & 0x3F))); out.push_back((char)(0x80 | (cp & 0x3F))); }
}
bool isCombining(uint32_t cp) { return cp >= 0x0300U && cp <= 0x036FU; }
bool isAsciiLetter(uint32_t cp) { return (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z'); }
} // namespace

const ComposeKeymap& composeKeymap() {
    static ComposeKeymap map = [] {
        ComposeKeymap result;
        const auto& api = xkbComposeApi();
        if (!api.library) return result;
        void* context = api.contextNew(0);
        if (!context) return result;
        struct RuleNames { const char* rules; const char* model; const char* layout; const char* variant; const char* options; };
        const RuleNames names{nullptr, nullptr, "vn", "us", nullptr};
        void* keymap = api.keymapNewFromNames(context, &names, 0);
        if (!keymap) { api.contextUnref(context); return result; }
        char* text = api.getString(keymap, 1);
        if (text) { result.text.assign(text); std::free(text); }
        const uint32_t min = api.minKeycode(keymap);
        const uint32_t max = api.maxKeycode(keymap);
        for (uint32_t code = min; code <= max; ++code) {
            const uint32_t layouts = api.numLayouts(keymap, code);
            for (uint32_t layout = 0; layout < layouts; ++layout) {
                const uint32_t levels = api.numLevels(keymap, code, layout);
                for (uint32_t level = 0; level < levels; ++level) {
                    const uint32_t* syms = nullptr;
                    const int count = api.getSyms(keymap, code, layout, level, &syms);
                    if (count <= 0 || !syms) continue;
                    uint32_t masks[8] = {0};
                    const int maskCount = api.getMods(keymap, code, layout, level, masks, 8);
                    const uint32_t mods = maskCount > 0 ? masks[0] : 0U;
                    for (int i = 0; i < count; ++i) {
                        const uint32_t sym = syms[i];
                        if (sym == 0U) continue;
                        auto it = result.keys.find(sym);
                        if (it == result.keys.end() || popcount32(mods) < popcount32(it->second.mods))
                            result.keys[sym] = ComposeKey{code >= 8U ? code - 8U : code, mods};
                    }
                }
            }
        }
        api.keymapUnref(keymap);
        api.contextUnref(context);
        return result;
    }();
    return map;
}

bool composeKeysyms(std::u32string_view text, std::vector<uint32_t>& keysyms) {
    keysyms.clear();
    auto flush = [&](const std::u32string& segment) -> bool {
        if (segment.empty()) return true;
        std::string utf8;
        for (uint32_t cp : segment) appendUtf8(utf8, cp);
        BronzeCore state{};
        if (!bronzecore_import(&state, 0, utf8.c_str())) return false;
        BronzeCoreEncoder encoder = BRONZECORE_ENCODER_XKB_COMPOSE;
        uint8_t buffer[1024];
        const auto result = bronzecore_commit(&state, 0, &encoder, buffer, sizeof(buffer));
        if (result.status != BRONZECORE_OUTPUT_OK || (result.bytes % 4U) != 0U) return false;
        std::vector<uint32_t> part;
        for (size_t i = 0; i < result.bytes; i += 4U)
            part.push_back((uint32_t)buffer[i] | ((uint32_t)buffer[i + 1] << 8U) | ((uint32_t)buffer[i + 2] << 16U) | ((uint32_t)buffer[i + 3] << 24U));
        for (size_t i = 0; i < part.size();) {
            if (i + 2 < part.size() && part[i] == 0xff20U && part[i + 1] == '-' && (part[i + 2] == 'd' || part[i + 2] == 'D')) {
                keysyms.push_back(part[i + 2] == 'd' ? 0x01f0U : 0x01d0U);
                i += 3;
            } else {
                keysyms.push_back(part[i]);
                ++i;
            }
        }
        return true;
    };
    std::u32string segment;
    for (size_t i = 0; i < text.size(); ++i) {
        const uint32_t cp = text[i];
        if (isCombining(cp)) {
            if (segment.empty()) return false;
            segment.push_back(cp);
            continue;
        }
        if (!segment.empty()) {
            if (!flush(segment)) return false;
            segment.clear();
        }
        if (cp >= 0x20U && cp <= 0x7EU && !isAsciiLetter(cp)) {
            keysyms.push_back(cp);
            continue;
        }
        if (isAsciiLetter(cp) || cp >= 0x80U) {
            segment.push_back(cp);
            continue;
        }
        return false;
    }
    if (!segment.empty() && !flush(segment)) return false;
    return true;
}
} // namespace td
