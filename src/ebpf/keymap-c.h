/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Keymap text editing shared by the preloaded shim and the tests. Plain C so
 * the shim stays free of C++ runtime dependencies. */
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
    /* 0 = the key's unshifted level, 1 = Shift. Uppercase codepoints share
     * the key with their lowercase form and are produced with Shift. */
    unsigned char shifts[TD_EBPF_REBIND_COUNT];
};

int td_keymap_add_unicode(const char* text, size_t len, char** out, size_t* out_len, uint32_t* out_base);

/* Keymap-text helpers shared with the addon: locate a section's end and map
 * an xkb key name to its evdev code. */
size_t td_keymap_section_end(const char* text, size_t len, const char* name);

/* Builds the extended keymap with non-ASCII codepoints rebound onto in-range
 * keycodes and fills the rebind table. Same contract as add_unicode plus the
 * table. */
#define TD_KEYMAP_MODE_HYBRID 0
#define TD_KEYMAP_MODE_EXTENDED 1
#define TD_KEYMAP_MODE_REBIND 2

int td_keymap_build(const char* text, size_t len, char** out, size_t* out_len, uint32_t* out_base, struct td_rebind_table* rebinds);
int td_keymap_build_mode(const char* text, size_t len, char** out, size_t* out_len, uint32_t* out_base, struct td_rebind_table* rebinds, int mode);

/* Same as td_keymap_build but the sacrificed keys come from the user's
 * list of xkb key names (for example "I147"). NULL keys or a zero count
 * selects the automatic set. */
int td_keymap_build_user(const char* text, size_t len, char** out, size_t* out_len, uint32_t* out_base, struct td_rebind_table* rebinds, const char* const* keys,
                            size_t keys_count);
int td_keymap_build_user_mode(const char* text, size_t len, char** out, size_t* out_len, uint32_t* out_base, struct td_rebind_table* rebinds, const char* const* keys,
                            size_t keys_count, int mode);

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
