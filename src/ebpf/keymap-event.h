/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Shared between the preloaded shim and the tests. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Shared with the preloaded shim, which is plain C. */
/* NOLINTBEGIN(cppcoreguidelines-macro-to-enum,modernize-macro-to-enum,cppcoreguidelines-use-enum-class,performance-enum-size,modernize-avoid-c-arrays,cppcoreguidelines-pro-bounds-constant-array-index,modernize-avoid-c-style-cast,cppcoreguidelines-pro-bounds-pointer-arithmetic,modernize-use-int-suffix,modernize-use-auto,modernize-use-integer-sign-comparison,modernize-use-nullptr) */

/* wl_keyboard.keymap is 16 bytes: object id, size|opcode, format, size.
 * An fd is a 0-bit argument on the wire and travels in SCM_RIGHTS, so the
 * body has no fd index and no serial. */
#define TD_EBPF_KEYMAP_EVENT_BYTES 16U
#define TD_EBPF_KEYMAP_OPCODE      0U
#define TD_EBPF_KEYMAP_SIZE_OFFSET 12U

/* Walks the Wayland wire stream at message boundaries and returns the offset
 * of the wl_keyboard.keymap event for `expected_object_id`, or -1.  The
 * object id comes from the daemon's libwayland-server observation, so this is
 * an exact protocol match, not a byte-pattern scan. */
static inline int td_ebpf_find_keymap_event(const unsigned char* bytes, size_t len, uint32_t expected_object_id, uint32_t old_size) {
    if (bytes == NULL || expected_object_id == 0U || len < 8U)
        return -1;
    size_t pos = 0;
    while (pos + 8U <= len) {
        uint32_t object_id = 0;
        uint32_t header    = 0;
        memcpy(&object_id, bytes + pos, sizeof(object_id));
        memcpy(&header, bytes + pos + 4, sizeof(header));
        const uint32_t message_size = header >> 16U;
        const uint32_t opcode       = header & 0xffffU;
        if (message_size < 8U || message_size > len - pos || (message_size % 4U) != 0U)
            return -1;
        if (opcode == TD_EBPF_KEYMAP_OPCODE && message_size == TD_EBPF_KEYMAP_EVENT_BYTES && object_id == expected_object_id) {
            uint32_t format     = 0;
            uint32_t event_size = 0;
            memcpy(&format, bytes + pos + 8U, sizeof(format));
            memcpy(&event_size, bytes + pos + TD_EBPF_KEYMAP_SIZE_OFFSET, sizeof(event_size));
            if (format == 1U && event_size == old_size)
                return (int)pos;
        }
        pos += message_size;
    }
    return -1;
}

/* Rewrites the size field of the keymap event at `offset`. */
static inline void td_ebpf_set_keymap_event_size(unsigned char* bytes, int offset, uint32_t new_size) {
    if (bytes == NULL || offset < 0)
        return;
    memcpy(bytes + offset + TD_EBPF_KEYMAP_SIZE_OFFSET, &new_size, sizeof(new_size));
}
/* NOLINTEND(cppcoreguidelines-macro-to-enum,modernize-macro-to-enum,cppcoreguidelines-use-enum-class,performance-enum-size,modernize-avoid-c-arrays,cppcoreguidelines-pro-bounds-constant-array-index,modernize-avoid-c-style-cast,cppcoreguidelines-pro-bounds-pointer-arithmetic,modernize-use-int-suffix,modernize-use-auto,modernize-use-integer-sign-comparison,modernize-use-nullptr) */
