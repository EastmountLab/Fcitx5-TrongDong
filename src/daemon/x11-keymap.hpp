/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include <cstdint>
#include <xcb/xcb.h>

namespace td {

    // X11 has no per-connection keymap event: a client translates keycodes with
    // the server's mapping, refreshed on MappingNotify. Typing arbitrary text
    // therefore means pointing a spare keycode at a Unicode keysym on the server
    // and pressing it, then putting the original mapping back. The spare range is
    // the same 248..255 the evdev keymap leaves without symbols.
    inline constexpr uint32_t kX11UnicodeFirstKeycode = 248;
    inline constexpr uint32_t kX11UnicodeLastKeycode  = 255;

    // Unicode keysym for a codepoint: 0x01000000 + codepoint (X11 protocol).
    uint32_t x11UnicodeKeysym(uint32_t codepoint);

    // Reads the keysym currently bound to `keycode` (0 when unbound). Returns
    // false when the server cannot be queried.
    bool x11KeycodeKeysym(xcb_connection_t* conn, uint32_t keycode, uint32_t& keysym);

    // True when every keysym level of `keycode` is unbound.
    bool x11KeycodeFree(xcb_connection_t* conn, uint32_t keycode);

    // Binds `keycode` to the Unicode keysym of `codepoint`. Returns false when the
    // server rejects the change.
    bool setX11UnicodeKeycode(xcb_connection_t* conn, uint32_t keycode, uint32_t codepoint);

    // Restores a previous binding (0 unbinds the keycode).
    bool restoreX11Keycode(xcb_connection_t* conn, uint32_t keycode, uint32_t keysym);

    /* Binds `count` consecutive keycodes starting at `firstKeycode` to the
 * Unicode keysyms of `codepoints` in ONE ChangeKeyboardMapping request, so
 * the server broadcasts a single MappingNotify for the whole burst and the
 * client refreshes once. Returns false when the request failed. */
    bool setX11UnicodeKeycodes(xcb_connection_t* conn, uint32_t firstKeycode, const uint32_t* codepoints, size_t count);

    /* Restores `count` consecutive keycodes in one request (keysym 0 = unbound). */
    bool restoreX11Keycodes(xcb_connection_t* conn, uint32_t firstKeycode, const uint32_t* keysyms, size_t count);
} // namespace td
