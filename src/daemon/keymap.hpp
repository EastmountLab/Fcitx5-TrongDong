/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace td {

    // Compositors reserve keycodes 248..255 for text input, but a real keymap
    // may already bind most of them (media keys), so the builder picks keycodes
    // the keymap declares and never binds, preferring this range. Mapping
    // Unicode keysyms there lets the backend type any codepoint through
    // wl_keyboard alone, without depending on text-input protocols.
    inline constexpr uint32_t kEbpfKeymapFirstKeycode = 248;
    inline constexpr uint32_t kEbpfKeymapLastKeycode  = 255;
    inline constexpr size_t   kEbpfKeymapSlots        = 8;

    struct EbpfKeymap {
        std::string text; // full XKB_V1 keymap to send through wl_keyboard.keymap
        // slot -> keycode (0 when the slot is unused) and the codepoint it types.
        std::array<uint32_t, kEbpfKeymapSlots> keycodes{};
        std::array<uint32_t, kEbpfKeymapSlots> codepoints{};
        size_t                                 count = 0;
    };

    // Returns the keycode that types `codepoint` in a keymap built for `codepoints`,
    // or 0 when the codepoint is not in the map.
    uint32_t ebpfKeycodeFor(const EbpfKeymap& keymap, uint32_t codepoint);

    // Builds a keymap that maps each codepoint onto one spare keycode, leaving
    // every other mapping byte-identical. Returns nullopt when the input is not a
    // keymap this builder understands or when the result does not compile.
    std::optional<EbpfKeymap> buildUnicodeKeymap(std::string_view original, std::span<const uint32_t> codepoints);

    // Compiles the keymap with libxkbcommon when the library is present. Returns
    // true when the library is unavailable: validation is best effort, not a
    // dependency.
    bool validateKeymap(std::string_view text);

    // Generates the default XKB keymap (honouring XKB_DEFAULT_* when set) so the
    // daemon can prebuild a keymap cache for nonblocking Wayland clients.
    // Returns an empty string when libxkbcommon or the XKB data is unavailable.
    std::string generateDefaultKeymap();

    struct ComposeKey {
        uint32_t keycode = 0;
        uint32_t mods    = 0;
    };
    struct ComposeKeymap {
        std::string text;
        std::unordered_map<uint32_t, ComposeKey> keys;
    };
    enum class KeyType { Two, Four, DeadFour, LetterEight, Level3 };
    struct KeymapSlot {
        uint32_t evdev = 0;
        KeyType type = KeyType::Two;
        std::vector<std::string> levels;
    };
    struct KeymapPreset {
        std::string name;
        std::vector<KeymapSlot> slots;
        bool appendUnicode = false;
    };
    std::optional<std::vector<KeymapPreset>> parseKeymapPresets(std::string_view text);
    // keys is indexed by Unicode scalar, or by the XKB keysym for a dead key.
    ComposeKeymap buildKeymapOverlay(std::string_view stock, std::span<const KeymapPreset* const> presets);
    uint32_t composeSymbolScalar(uint32_t symbol);
    // Converts committed UTF-8 text into XKB Compose keysyms (BronzeCore
    // XKB_COMPOSE encoder). Returns false when a character cannot be encoded.
    bool composeKeysyms(std::u32string_view text, std::vector<uint32_t>& keysyms);

} // namespace td
