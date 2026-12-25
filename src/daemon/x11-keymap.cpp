/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "x11-keymap.hpp"

#include <cstdlib>
#include <memory>
#include <vector>

namespace td {
    namespace {

        using MappingReply = std::unique_ptr<xcb_get_keyboard_mapping_reply_t, decltype(&std::free)>;

        MappingReply keyboardMapping(xcb_connection_t* conn, uint32_t keycode) {
            return {xcb_get_keyboard_mapping_reply(conn, xcb_get_keyboard_mapping(conn, static_cast<xcb_keycode_t>(keycode), 1), nullptr), &std::free};
        }

        bool changeKeycode(xcb_connection_t* conn, uint32_t keycode, uint32_t keysym) {
            if ((conn == nullptr) || (keycode < 8U) || (keycode > 255U))
                return false;
            const xcb_void_cookie_t                                          cookie = xcb_change_keyboard_mapping_checked(conn, 1, static_cast<xcb_keycode_t>(keycode), 1, &keysym);
            const std::unique_ptr<xcb_generic_error_t, decltype(&std::free)> error(xcb_request_check(conn, cookie), &std::free);
            return error == nullptr;
        }

    } // namespace

    uint32_t x11UnicodeKeysym(uint32_t codepoint) {
        if ((codepoint == 0U) || (codepoint > 0x10FFFFU))
            return 0;
        return 0x01000000U | codepoint;
    }

    bool x11KeycodeKeysym(xcb_connection_t* conn, uint32_t keycode, uint32_t& keysym) {
        if ((conn == nullptr) || (keycode < 8U) || (keycode > 255U))
            return false;
        const MappingReply reply = keyboardMapping(conn, keycode);
        if ((reply == nullptr) || (reply->keysyms_per_keycode == 0U))
            return false;
        keysym = *xcb_get_keyboard_mapping_keysyms(reply.get());
        return true;
    }

    bool x11KeycodeFree(xcb_connection_t* conn, uint32_t keycode) {
        if ((conn == nullptr) || (keycode < 8U) || (keycode > 255U))
            return false;
        const MappingReply reply = keyboardMapping(conn, keycode);
        if ((reply == nullptr) || (reply->keysyms_per_keycode == 0U))
            return false;
        const uint32_t* syms = xcb_get_keyboard_mapping_keysyms(reply.get());
        for (uint32_t i = 0; i < reply->keysyms_per_keycode; ++i)
            if (syms[i] != 0U)
                return false;
        return true;
    }

    bool setX11UnicodeKeycode(xcb_connection_t* conn, uint32_t keycode, uint32_t codepoint) {
        const uint32_t keysym = x11UnicodeKeysym(codepoint);
        if (keysym == 0U)
            return false;
        return changeKeycode(conn, keycode, keysym);
    }

    bool restoreX11Keycode(xcb_connection_t* conn, uint32_t keycode, uint32_t keysym) {
        return changeKeycode(conn, keycode, keysym);
    }

    bool setX11UnicodeKeycodes(xcb_connection_t* conn, uint32_t firstKeycode, const uint32_t* codepoints, size_t count) {
        if ((conn == nullptr) || (codepoints == nullptr) || count == 0U || count > 8U)
            return false;
        if ((firstKeycode < 8U) || (firstKeycode + count - 1U > 255U))
            return false;
        std::vector<uint32_t> keysyms(count, 0U);
        for (size_t i = 0; i < count; ++i) {
            keysyms[i] = x11UnicodeKeysym(codepoints[i]);
            if (keysyms[i] == 0U)
                return false;
        }
        const xcb_void_cookie_t cookie = xcb_change_keyboard_mapping_checked(conn, static_cast<uint8_t>(count), static_cast<xcb_keycode_t>(firstKeycode), 1, keysyms.data());
        const std::unique_ptr<xcb_generic_error_t, decltype(&std::free)> error(xcb_request_check(conn, cookie), &std::free);
        return error == nullptr;
    }

    bool restoreX11Keycodes(xcb_connection_t* conn, uint32_t firstKeycode, const uint32_t* keysyms, size_t count) {
        if ((conn == nullptr) || (keysyms == nullptr) || count == 0U || count > 8U)
            return false;
        if ((firstKeycode < 8U) || (firstKeycode + count - 1U > 255U))
            return false;
        const xcb_void_cookie_t cookie = xcb_change_keyboard_mapping_checked(conn, static_cast<uint8_t>(count), static_cast<xcb_keycode_t>(firstKeycode), 1, keysyms);
        const std::unique_ptr<xcb_generic_error_t, decltype(&std::free)> error(xcb_request_check(conn, cookie), &std::free);
        return error == nullptr;
    }

} // namespace td
