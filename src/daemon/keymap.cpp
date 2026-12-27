/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "keymap.hpp"
#include <charconv>
#include <sstream>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <map>
#include <cstring>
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
    void* (*keymapNewFromString)(void*, const char*, int, int) = nullptr;
    void (*keymapUnref)(void*) = nullptr;
    uint32_t (*toScalar)(uint32_t) = nullptr;
    uint32_t (*numLayouts)(void*, uint32_t) = nullptr;
    uint32_t (*numLevels)(void*, uint32_t, uint32_t) = nullptr;
    int (*getSyms)(void*, uint32_t, uint32_t, uint32_t, const uint32_t**) = nullptr;
    size_t (*getMods)(void*, uint32_t, uint32_t, uint32_t, uint32_t*, size_t) = nullptr;
    ~XkbComposeApi() { if (library) dlclose(library); }
};
const XkbComposeApi& xkbComposeApi() {
    static XkbComposeApi api = [] {
        XkbComposeApi a;
        a.library = dlopen("libxkbcommon.so.0", RTLD_NOW | RTLD_LOCAL);
        if (!a.library) return a;
        a.contextNew = reinterpret_cast<void* (*)(int)>(dlsym(a.library, "xkb_context_new"));
        a.contextUnref = reinterpret_cast<void (*)(void*)>(dlsym(a.library, "xkb_context_unref"));
        a.keymapNewFromString = reinterpret_cast<void* (*)(void*, const char*, int, int)>(dlsym(a.library, "xkb_keymap_new_from_string"));
        a.keymapUnref = reinterpret_cast<void (*)(void*)>(dlsym(a.library, "xkb_keymap_unref"));
        a.toScalar = reinterpret_cast<uint32_t (*)(uint32_t)>(dlsym(a.library, "xkb_keysym_to_utf32"));
        a.numLayouts = reinterpret_cast<uint32_t (*)(void*, uint32_t)>(dlsym(a.library, "xkb_keymap_num_layouts_for_key"));
        a.numLevels = reinterpret_cast<uint32_t (*)(void*, uint32_t, uint32_t)>(dlsym(a.library, "xkb_keymap_num_levels_for_key"));
        a.getSyms = reinterpret_cast<int (*)(void*, uint32_t, uint32_t, uint32_t, const uint32_t**)>(dlsym(a.library, "xkb_keymap_key_get_syms_by_level"));
        a.getMods = reinterpret_cast<size_t (*)(void*, uint32_t, uint32_t, uint32_t, uint32_t*, size_t)>(dlsym(a.library, "xkb_keymap_key_get_mods_for_level"));
        if (!a.contextNew || !a.contextUnref || !a.keymapNewFromString || !a.toScalar || !a.keymapUnref || !a.numLayouts || !a.numLevels || !a.getSyms || !a.getMods) {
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

uint32_t composeSymbolScalar(uint32_t symbol) {
    const auto& api = xkbComposeApi();
    const auto cp = api.library ? api.toScalar(symbol) : 0U;
    return cp != 0U ? cp : symbol;
}

std::optional<std::vector<KeymapPreset>> parseKeymapPresets(std::string_view text) {
    if (text.empty() || text.size() > 65536U)
        return std::nullopt;
    constexpr std::array<std::string_view, 4> presetNames{"extended", "ansi24", "compact", "dead8"};
    constexpr std::array<std::string_view, 19> namedSymbols{
        "abreve", "Abreve", "acircumflex", "Acircumflex", "ecircumflex", "Ecircumflex",
        "ocircumflex", "Ocircumflex", "ohorn", "Ohorn", "uhorn", "Uhorn", "dstroke", "Dstroke",
        "dead_grave", "dead_acute", "dead_hook", "dead_tilde", "dead_belowdot"
    };
    std::istringstream input{std::string(text)};
    std::vector<KeymapPreset> result;
    for (std::string line; std::getline(input, line);) {
        if (const auto comment = line.find('#'); comment != line.npos)
            line.resize(comment);
        std::istringstream words(line);
        std::string word, extra;
        if (!(words >> word))
            continue;
        if (word.starts_with('[') && word.ends_with(']')) {
            const auto name = word.substr(1, word.size() - 2);
            if ((words >> extra) || std::ranges::find(presetNames, name) == presetNames.end() ||
                std::ranges::any_of(result, [&](const auto& p) { return p.name == name; }))
                return std::nullopt;
            result.push_back({.name = name, .slots = {}, .appendUnicode = false});
            continue;
        }
        if (result.empty())
            return std::nullopt;
        auto& preset = result.back();
        if (word == "append") {
            if (!(words >> word) || word != "unicode" || (words >> extra) ||
                preset.appendUnicode || preset.name != "extended" || !preset.slots.empty())
                return std::nullopt;
            preset.appendUnicode = true;
            continue;
        }
        std::string code, type;
        if (word != "key" || preset.name == "extended" || !(words >> code >> type))
            return std::nullopt;
        KeymapSlot slot;
        const auto [end, err] = std::from_chars(code.data(), code.data() + code.size(), slot.evdev);
        if (err != std::errc{} || end != code.data() + code.size() || slot.evdev == 0U ||
            slot.evdev > 767U ||
            std::ranges::any_of(preset.slots, [&](const auto& s) { return s.evdev == slot.evdev; }))
            return std::nullopt;
        size_t count = 0;
        if (type == "two") { slot.type = KeyType::Two; count = 2; }
        else if (type == "four") { slot.type = KeyType::Four; count = 4; }
        else if (type == "dead4") { slot.type = KeyType::DeadFour; count = 4; }
        else if (type == "letter8") { slot.type = KeyType::LetterEight; count = 8; }
        else if (type == "level3") { slot.type = KeyType::Level3; }
        else return std::nullopt;
        for (size_t i = 0; i < count; ++i) {
            if (!(words >> word))
                return std::nullopt;
            if (word == "-") {
                slot.levels.emplace_back();
                continue;
            }
            const bool ascii = word.size() == 1U && isAsciiLetter(static_cast<unsigned char>(word[0]));
            const bool unicode = word.size() >= 5U && word.size() <= 7U && word[0] == 'U' &&
                std::ranges::all_of(std::string_view(word).substr(1), [](char ch) {
                    return (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'F');
                });
            if (!ascii && !unicode && std::ranges::find(namedSymbols, word) == namedSymbols.end())
                return std::nullopt;
            slot.levels.push_back(word);
        }
        if (words >> extra)
            return std::nullopt;
        if (slot.type == KeyType::LetterEight &&
            (slot.levels[0].size() != 1 || slot.levels[1].size() != 1 ||
             slot.levels[0][0] < 'a' || slot.levels[0][0] > 'z' ||
             slot.levels[1][0] != slot.levels[0][0] - ('a' - 'A')))
            return std::nullopt;
        preset.slots.push_back(std::move(slot));
    }
    if (result.size() != presetNames.size() ||
        std::ranges::any_of(result, [](const auto& p) { return p.slots.empty() && !p.appendUnicode; }))
        return std::nullopt;
    return result;
}

ComposeKeymap buildKeymapOverlay(std::string_view stock, std::span<const KeymapPreset* const> presets) {
    constexpr std::array<uint32_t, 21> extraAnsi{
        87, 88, 96, 97, 98, 99, 100, 102, 103, 104, 105, 106, 107, 108, 109,
        110, 111, 119, 125, 126, 127
    };
    std::map<uint32_t, KeymapSlot> slots;
    std::map<uint32_t, char> letters;
    bool level3 = false;
    for (const auto* preset : presets) {
        for (const auto& slot : preset->slots) {
            const bool ansi = slot.evdev <= 83 || std::ranges::find(extraAnsi, slot.evdev) != extraAnsi.end();
            if ((slot.type == KeyType::LetterEight) != ansi || (slot.evdev >= 113 && slot.evdev <= 115))
                return {};
            if (slot.type == KeyType::LetterEight)
                letters.emplace(slot.evdev, slot.levels[0][0]);
            if (slot.type == KeyType::Four || slot.type == KeyType::DeadFour || slot.type == KeyType::Level3)
                level3 = true;
            auto [it, fresh] = slots.try_emplace(slot.evdev, slot);
            if (!fresh && (it->second.type != slot.type || it->second.levels != slot.levels))
                return {};
        }
    }
    const auto syms = findSection(stock, kSymbolsSection);
    const auto codes = findSection(stock, kKeycodesSection);
    const auto& api = xkbComposeApi();
    if (!syms.valid() || !codes.valid() || !api.library || slots.empty())
        return {};
    const auto declared = keycodeDeclarations(stock, codes);
    if (!letters.empty()) {
        const auto bindings = stock.substr(syms.begin, syms.end - syms.begin);
        // The US map can reserve Mod3/5 for its virtual selector slots. Do
        // not reuse either bit if the user assigned it to another key.
        for (const auto& [modifier, allowed] :
             {std::pair{"modifier_map Mod3 ", "<LVL5>"}, std::pair{"modifier_map Mod5 ", "<LVL3>"}}) {
            for (size_t pos = 0; (pos = bindings.find(modifier, pos)) != std::string_view::npos;) {
                const auto start = bindings.find('{', pos);
                const auto end = bindings.find('}', pos);
                if (start == std::string_view::npos || end == std::string_view::npos || end <= start)
                    return {};
                const auto content = bindings.substr(start + 1, end - start - 1);
                const auto first = content.find_first_not_of(" \t\r\n");
                const auto last = content.find_last_not_of(" \t\r\n");
                if (first != std::string_view::npos && content.substr(first, last - first + 1) != allowed)
                    return {};
                pos = end + 1;
            }
        }
        // This overlay reserves the ordinary US letter levels. Do not
        // replace higher layers or non-QWERTY symbols on another layout.
        void* context = api.contextNew(0);
        if (!context)
            return {};
        const std::string original(stock);
        void* map = api.keymapNewFromString(context, original.c_str(), 1, 0);
        bool compatible = map != nullptr;
        for (const auto& [evdev, lower] : letters) {
            const uint32_t code = evdev + 8U;
            if (!compatible || api.numLayouts(map, code) != 1U || api.numLevels(map, code, 0) != 2U) {
                compatible = false;
                break;
            }
            for (uint32_t level = 0; level < 2U; ++level) {
                const uint32_t* syms = nullptr;
                const auto expected = static_cast<uint32_t>(lower - (level == 1U ? 'a' - 'A' : 0));
                if (api.getSyms(map, code, 0, level, &syms) != 1 || syms[0] != expected) {
                    compatible = false;
                    break;
                }
            }
        }
        // A physical AltGr/Level5 may be supplied by a compat action rather
        // than listed in modifier_map. Reject those selectors on ANSI keys.
        for (uint32_t evdev = 1; compatible && evdev <= 127; ++evdev) {
            if (evdev > 83 && std::ranges::find(extraAnsi, evdev) == extraAnsi.end())
                continue;
            const uint32_t code = evdev + 8U;
            const auto groups = api.numLayouts(map, code);
            for (uint32_t group = 0; compatible && group < groups; ++group) {
                const auto levels = api.numLevels(map, code, group);
                for (uint32_t level = 0; level < levels; ++level) {
                    const uint32_t* base = nullptr;
                    const int count = api.getSyms(map, code, group, level, &base);
                    for (int i = 0; i < count; ++i)
                        if ((base[i] >= 0xfe03U && base[i] <= 0xfe05U) ||
                            (base[i] >= 0xfe11U && base[i] <= 0xfe13U))
                            compatible = false;
                }
            }
        }
        if (map)
            api.keymapUnref(map);
        api.contextUnref(context);
        if (!compatible)
            return {};
    }

    std::string symbols(stock.substr(syms.begin, syms.end - syms.begin));
    std::string additions;
    for (const auto& [evdev, slot] : slots) {
        const auto it = std::ranges::find_if(declared, [evdev](const auto& entry) {
            return entry.second == evdev + 8U;
        });
        if (it == declared.end())
            return {};
        const std::string name = "<" + std::string(it->first) + ">";
        for (size_t pos = 0; pos < symbols.size();) {
            const auto end = symbols.find('\n', pos);
            const auto length = (end == std::string::npos ? symbols.size() : end) - pos;
            const auto line = std::string_view(symbols).substr(pos, length);
            const auto first = line.find_first_not_of(" \t");
            const auto content = first == std::string_view::npos ? std::string_view{} : line.substr(first);
            if (content.starts_with("modifier_map") && content.find(name) != std::string_view::npos)
                return {};
            if (content.starts_with("key ") && content.find(name) != std::string_view::npos && content.find(name) == content.find('<')) {
                const auto open = symbols.find('{', pos + first);
                if (open == std::string::npos)
                    return {};
                size_t close = open + 1;
                unsigned depth = 1;
                for (; close < symbols.size() && depth != 0; ++close) {
                    if (symbols[close] == '{') ++depth;
                    if (symbols[close] == '}') --depth;
                }
                const auto semi = symbols.find_first_not_of(" \t\r\n", close);
                if (semi == std::string::npos || symbols[semi] != ';')
                    return {};
                symbols.erase(pos, semi + 1 - pos);
                continue;
            }
            pos = end == std::string::npos ? symbols.size() : end + 1;
        }
        const bool selector = slot.type == KeyType::Level3;
        const char* type = slot.type == KeyType::LetterEight ? "TD_ANSI24"
                         : slot.type == KeyType::DeadFour ? "TD_DEAD8"
                         : slot.type == KeyType::Four ? "TD_COMPACT"
                         : selector ? "ONE_LEVEL" : "TWO_LEVEL";
        additions += "\tkey " + name + " { type=\"" + type + "\", [ ";
        if (selector) {
            additions += "ISO_Level3_Shift ], actions[Group1]=[ SetMods(modifiers=Mod5) ] };\n";
            additions += "\tmodifier_map Mod5 { " + name + " };\n";
        } else {
            for (size_t i = 0; i < slot.levels.size(); ++i) {
                if (i != 0) additions += ", ";
                additions += slot.levels[i].empty() ? "NoSymbol" : slot.levels[i];
            }
            additions += " ] };\n";
        }
    }
    ComposeKeymap result;
    result.text = std::string(stock.substr(0, syms.begin)) + symbols + additions + std::string(stock.substr(syms.end));
    if (level3) {
        const auto types = findSection(result.text, "xkb_types");
        if (!types.valid())
            return {};
        result.text.insert(types.end, R"XKB(
    type "TD_COMPACT" {
        modifiers=Shift+Mod5;
        map[Shift]=2;
        map[Mod5]=3;
        map[Shift+Mod5]=4;
    };
    type "TD_DEAD8" {
        modifiers=Shift+Lock+Mod5;
        map[Shift]=2;
        map[Lock]=2;
        map[Mod5]=3;
        map[Shift+Mod5]=4;
        map[Lock+Mod5]=3;
        map[Shift+Lock+Mod5]=4;
    };
)XKB");
    }
    if (!letters.empty()) {
        const auto types = findSection(result.text, "xkb_types");
        if (!types.valid())
            return {};
        result.text.insert(types.end, R"XKB(
    type "TD_ANSI24" {
        modifiers=Shift+Lock+Mod3+Mod5;
        map[Shift]=2;
        map[Lock]=2;
        map[Shift+Lock]=1;
        map[Mod5]=3;
        map[Lock+Mod5]=3;
        map[Shift+Mod5]=4;
        map[Shift+Lock+Mod5]=4;
        map[Mod3]=5;
        map[Lock+Mod3]=5;
        map[Shift+Mod3]=6;
        map[Shift+Lock+Mod3]=6;
        map[Mod3+Mod5]=7;
        map[Lock+Mod3+Mod5]=7;
        map[Shift+Mod3+Mod5]=8;
        map[Shift+Lock+Mod3+Mod5]=8;
    };
)XKB");
    }
    void* context = api.contextNew(0);
    if (!context)
        return {};
    void* map = api.keymapNewFromString(context, result.text.c_str(), 1, 0);
    if (!map) {
        api.contextUnref(context);
        return {};
    }
    auto insert = [&](uint32_t code, uint32_t level, bool slot) {
        const uint32_t* values = nullptr;
        if (api.getSyms(map, code, 0, level, &values) != 1 || values[0] == 0)
            return;
        const auto symbol = values[0];
        const auto cp = api.toScalar(symbol);
        const auto scalar = cp != 0 ? cp : symbol;
        if (!slot && (cp < 32 || cp > 126))
            return;
        uint32_t masks[8]{};
        if (api.getMods(map, code, 0, level, masks, 8) == 0)
            return;
        auto it = result.keys.find(scalar);
        if (it == result.keys.end() || popcount32(masks[0]) < popcount32(it->second.mods))
            result.keys[scalar] = {code - 8U, masks[0]};
    };
    for (const auto& [name, code] : declared) {
        (void)name;
        if (code < 8)
            continue;
        const auto it = slots.find(code - 8U);
        if (it != slots.end() && it->second.type == KeyType::Level3)
            continue;
        const bool slot = it != slots.end();
        const auto levels = api.numLevels(map, code, 0);
        for (uint32_t level = 0; level < levels && (slot || level < 2U); ++level)
            insert(code, level, slot);
    }
    api.keymapUnref(map);
    api.contextUnref(context);
    return result;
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
