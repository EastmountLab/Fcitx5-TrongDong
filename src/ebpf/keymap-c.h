/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Keymap text editing shared by the daemon and the tests. Plain C so the
 * tests stay free of C++ runtime dependencies. */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Adds the Unicode table (trongdong-ebpf-unicode-table.h) to a compiled XKB_V1
 * keymap: new keycodes start at `maximum + 1`, so nothing the keymap already
 * uses is touched. On success returns 0 and stores a malloc'd copy in *out
 * (caller frees), its length in *out_len and the first keycode in *out_base. */
/* Rebind table: non-ASCII codepoints bound onto in-range keycodes the stock
 * layout already declares (clients such as Chromium ignore keycodes beyond
 * their built-in evdev table). TD_EBPF_REBIND_COUNT entries; entry i maps
 * rebind_codepoints[i] to rebind_evdevs[i] (0 when unused). */
#define TD_EBPF_REBIND_COUNT 180
struct td_rebind_table {
    uint32_t codepoints[TD_EBPF_REBIND_COUNT];
    uint32_t evdevs[TD_EBPF_REBIND_COUNT];
    /* XKB depressed modifier mask; direct layouts can also use Level3. */
    unsigned char mods[TD_EBPF_REBIND_COUNT];
};

int td_keymap_add_unicode(const char* text, size_t len, char** out, size_t* out_len, uint32_t* out_base);

/* Looks up a rebound evdev keycode, 0 when the codepoint is not rebound. */
uint32_t td_keymap_rebind_find(const struct td_rebind_table* table, uint32_t codepoint);

/* Whether evdev is in the client-safe (Chromium DomCode-known) target set. */
int td_keymap_client_safe_evdev(uint32_t evdev);

/* ASCII routing derived from the same keymap text: for the ASCII codepoint
 * returns the evdev wire keycode that types it (0 when unknown) and sets
 * *shift when the character sits on a shift level. */
void td_keymap_ascii_lookup(uint32_t codepoint, uint32_t* evdev, int* shift);

/* Snapshot of the ASCII routing table for one client keymap, so clients with
 * different layouts do not overwrite each other's mapping. */
struct td_ascii_table {
    unsigned char keycode[0x5F];
    unsigned char shift[0x5F];
};

/* Fills *table from the keymap text (no-op when the text is not a full
 * keymap); returns 0 when the table is usable. */
int td_keymap_ascii_build(const char* text, size_t len, struct td_ascii_table* table);

/* Looks up in an explicit table. */
void td_keymap_ascii_find(const struct td_ascii_table* table, uint32_t codepoint, uint32_t* evdev, int* shift);

/* Rebinds in-range keycodes (media keys the layout already binds) to the
 * given Unicode codepoints, so clients that ignore keycodes beyond their
 * built-in evdev table (Chromium) still receive them. On success returns 0,
 * stores a malloc'd keymap in *out (caller frees), its length in *out_len,
 * and fills rebinds[i] with the evdev keycode now carrying codepoints[i].
 * `count` must not exceed TD_EBPF_REBIND_MAX. */
#define TD_EBPF_REBIND_MAX 16U
#ifdef __cplusplus
}
#endif
