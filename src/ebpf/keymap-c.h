/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Keymap text editing shared by the daemon and the tests. Plain C so the
 * tests stay free of C++ runtime dependencies. */
#pragma once
#include "auto-keymap/codec-inventory.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Adds a codec inventory to a compiled XKB_V1 keymap: new keycodes start at
 * `maximum + 1`, so nothing the keymap already uses is touched.  The marker
 * records the codec id and inventory count so a second pass with the same
 * inventory returns the existing base and a different inventory is rejected.
 * On success returns 0 and stores a malloc'd copy in *out (caller frees), its
 * length in *out_len and the first keycode in *out_base. */
/* Rebind table: non-ASCII codepoints bound onto in-range keycodes the stock
 * layout already declares (clients such as Chromium ignore keycodes beyond
 * their built-in evdev table).  `count` is the number of live entries; entry i
 * maps codepoints[i] to evdevs[i] (0 when unused). */
struct td_rebind_table {
    uint32_t count;
    uint32_t codepoints[TD_CODEC_INVENTORY_MAX];
    uint32_t evdevs[TD_CODEC_INVENTORY_MAX];
    /* XKB depressed modifier mask; direct layouts can also use Level3. */
    unsigned char mods[TD_CODEC_INVENTORY_MAX];
};

int td_keymap_add_inventory(const char* text, size_t len, const uint32_t* codepoints, size_t count,
                            uint32_t codec, char** out, size_t* out_len, uint32_t* out_base);

/* Convenience wrapper for the Unicode/Unicode NFD inventory. */
int td_keymap_add_unicode(const char* text, size_t len, char** out, size_t* out_len,
                          uint32_t* out_base);

/* Looks up a rebound evdev keycode, 0 when the codepoint is not rebound. */
uint32_t td_keymap_rebind_find(const struct td_rebind_table* table, uint32_t codepoint);

/* ASCII routing derived from the same keymap text: for the ASCII codepoint
 * returns the evdev wire keycode that types it (0 when unknown) and sets
 * *shift when the character sits on a shift level. */
void td_keymap_ascii_lookup(uint32_t codepoint, uint32_t* evdev, int* shift);

/* Snapshot of the ASCII routing table for one client keymap, so clients with
 * different layouts do not overwrite each other's mapping. */
struct td_ascii_table {
    uint32_t keycode[0x5F];
    unsigned char shift[0x5F];
};

/* Fills *table from the keymap text (no-op when the text is not a full
 * keymap); returns 0 when the table is usable. */
int td_keymap_ascii_build(const char* text, size_t len, struct td_ascii_table* table);

/* Looks up in an explicit table. */
void td_keymap_ascii_find(const struct td_ascii_table* table, uint32_t codepoint, uint32_t* evdev,
                          int* shift);

#ifdef __cplusplus
}
#endif
