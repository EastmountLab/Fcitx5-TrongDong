/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "ebpf/keymap-c.h"
#include "ebpf/unicode-table.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct buffer {
    char*  data;
    size_t length;
    size_t capacity;
    int    failed;
};

static void append(struct buffer* buffer, const char* data, size_t length) {
    if (buffer->failed)
        return;
    if (buffer->length + length > buffer->capacity) {
        size_t capacity = buffer->capacity == 0 ? 65536U : buffer->capacity;
        while (capacity < buffer->length + length)
            capacity *= 2U;
        char* grown = (char*)realloc(buffer->data, capacity);
        if (grown == NULL) {
            buffer->failed = 1;
            return;
        }
        buffer->data     = grown;
        buffer->capacity = capacity;
    }
    memcpy(buffer->data + buffer->length, data, length);
    buffer->length += length;
}

static void append_text(struct buffer* buffer, const char* text) {
    append(buffer, text, strlen(text));
}

/* Position of the line that closes the named section, or 0 when absent. */
static size_t section_end(const char* text, size_t len, const char* name) {
    const size_t name_len = strlen(name);
    size_t       pos      = 0;
    while (pos < len) {
        size_t end = pos;
        while (end < len && text[end] != '\n')
            ++end;
        if (end - pos >= name_len && memcmp(text + pos, name, name_len) == 0) {
            size_t cursor = end + 1;
            while (cursor < len) {
                size_t stop = cursor;
                while (stop < len && text[stop] != '\n')
                    ++stop;
                if (stop - cursor >= 2 && text[cursor] == '}' && text[cursor + 1] == ';')
                    return cursor;
                cursor = stop + 1;
            }
            return 0;
        }
        pos = end + 1;
    }
    return 0;
}

/* Locates "maximum = N;" inside the keycodes section: start of the number and
 * its end, so the caller can splice a different value in. */
static int keymap_maximum(const char* text, size_t section_end_pos, uint32_t* maximum, size_t* value_begin, size_t* value_end) {
    for (size_t pos = 0; pos + 8 < section_end_pos; ++pos) {
        if (memcmp(text + pos, "maximum", 7) != 0)
            continue;
        size_t cursor = pos + 7;
        while (cursor < section_end_pos && (text[cursor] == ' ' || text[cursor] == '\t'))
            ++cursor;
        if (cursor >= section_end_pos || text[cursor] != '=')
            continue;
        ++cursor;
        while (cursor < section_end_pos && (text[cursor] == ' ' || text[cursor] == '\t'))
            ++cursor;
        const size_t begin = cursor;
        uint32_t     value = 0;
        while (cursor < section_end_pos && text[cursor] >= '0' && text[cursor] <= '9') {
            value = (value * 10U) + (uint32_t)(text[cursor] - '0');
            ++cursor;
        }
        if (cursor > begin) {
            *maximum     = value;
            *value_begin = begin;
            *value_end   = cursor;
            return 1;
        }
    }
    return 0;
}

/* Alias table: keycode names seen in the keycodes section. */
#define ASCII_ALIAS_MAX 512
struct ascii_alias_entry {
    char     name[16];
    uint32_t evdev;
};
static struct ascii_alias_entry ascii_aliases[ASCII_ALIAS_MAX];
static size_t                   ascii_alias_count;
static const char*              ascii_text_base;
static unsigned char            ascii_keycode_storage[0x5F];
static unsigned char            ascii_shift_storage[0x5F];
static unsigned char*           ascii_keycode = ascii_keycode_storage;
static unsigned char*           ascii_shift   = ascii_shift_storage;

static void                     ascii_alias(size_t name_begin, size_t name_end, uint32_t evdev) {
    if (ascii_alias_count >= ASCII_ALIAS_MAX)
        return;
    const size_t n = name_end - name_begin;
    if (n == 0 || n >= sizeof(ascii_aliases[0].name))
        return;
    struct ascii_alias_entry* slot = &ascii_aliases[ascii_alias_count++];
    memcpy(slot->name, ascii_text_base + name_begin, n);
    slot->name[n] = 0;
    slot->evdev   = evdev;
}

static uint32_t ascii_keycode_for(size_t name_begin, size_t name_end) {
    const size_t n = name_end - name_begin;
    if (n == 0 || n >= sizeof(ascii_aliases[0].name))
        return 0;
    char name[16];
    memcpy(name, ascii_text_base + name_begin, n);
    name[n] = 0;
    for (size_t i = 0; i < ascii_alias_count; ++i)
        if (strcmp(ascii_aliases[i].name, name) == 0)
            return ascii_aliases[i].evdev;
    return 0;
}

/* Binds a keysym name to an evdev keycode at the given level. */
static void ascii_bind(const char* text, size_t sym_begin, size_t sym_end, uint32_t evdev, int level1) {
    const size_t n = sym_end - sym_begin;
    if (n == 0 || n >= 32)
        return;
    char name[32];
    memcpy(name, text + sym_begin, n);
    name[n] = 0;
    /* Single-character names are the ASCII letters/digits themselves. */
    uint32_t cp = 0;
    if (n > 2 && name[0] == '0' && name[1] == 'x') {
        /* libxkbcommon's serializer writes keysyms as hex: 0x31 is '1'. */
        char*      end   = NULL;
        const long value = strtol(name, &end, 16);
        if (end != NULL && *end == 0 && value >= 0x20 && value <= 0x7e)
            cp = (uint32_t)value;
    } else if (n == 1) {
        const char c = name[0];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
            cp = (uint32_t)c;
    } else {
        /* Named keysyms for punctuation. */
        static const struct {
            const char* name;
            uint32_t    cp;
        } table[] = {
            {"space", 0x20},      {"exclam", 0x21},    {"quotedbl", 0x22},    {"numbersign", 0x23}, {"dollar", 0x24},       {"percent", 0x25},     {"ampersand", 0x26},
            {"apostrophe", 0x27}, {"parenleft", 0x28}, {"parenright", 0x29},  {"asterisk", 0x2A},   {"plus", 0x2B},         {"comma", 0x2C},       {"minus", 0x2D},
            {"period", 0x2E},     {"slash", 0x2F},     {"colon", 0x3A},       {"semicolon", 0x3B},  {"less", 0x3C},         {"equal", 0x3D},       {"greater", 0x3E},
            {"question", 0x3F},   {"at", 0x40},        {"bracketleft", 0x5B}, {"backslash", 0x5C},  {"bracketright", 0x5D}, {"asciicircum", 0x5E}, {"underscore", 0x5F},
            {"grave", 0x60},      {"braceleft", 0x7B}, {"bar", 0x7C},         {"braceright", 0x7D}, {"asciitilde", 0x7E},
        };
        for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); ++i)
            if (strcmp(name, table[i].name) == 0) {
                cp = table[i].cp;
                break;
            }
    }
    if (cp < 0x20U || cp > 0x7EU)
        return;
    const size_t index = cp - 0x20U;
    if (level1) {
        if (ascii_keycode[index] == 0) {
            ascii_keycode[index] = (unsigned char)evdev;
            ascii_shift[index]   = 0;
        }
    } else if (ascii_shift[index] == 0 && ascii_keycode[index] == 0) {
        /* No level-1 binding yet: remember the shifted one. */
        ascii_keycode[index] = (unsigned char)evdev;
        ascii_shift[index]   = 1;
    }
}

/* ASCII routing table derived from the keymap text: for each ASCII codepoint
 * the evdev keycode whose keysym is that character (any level) and whether a
 * shift level is needed. The injector reads these back from the extended
 * keymap, so the mapping honours the active layout instead of assuming
 * QWERTY. */

/* Parses `key <NAME> { [ ... ] }` entries and the keycode section to build the
 * ASCII table. */
static void ascii_map(const char* text, size_t len) {
    /* Parse into temporaries and commit only when both sections were found:
     * a later call whose text is not a full keymap must not wipe the table a
     * previous client is still relying on. */
    unsigned char keycode[0x5F];
    unsigned char shift[0x5F];
    memset(keycode, 0, sizeof(keycode));
    memset(shift, 0, sizeof(shift));
    ascii_text_base                    = text;
    unsigned char* const saved_keycode = ascii_keycode;
    unsigned char* const saved_shift   = ascii_shift;
    ascii_keycode                      = keycode;
    ascii_shift                        = shift;
    const size_t keycodes_end          = section_end(text, len, "xkb_keycodes");
    const size_t symbols_end           = section_end(text, len, "xkb_symbols");
    ascii_keycode                      = saved_keycode;
    ascii_shift                        = saved_shift;
    if (keycodes_end == 0 || symbols_end == 0)
        return;
    memcpy(ascii_keycode, keycode, sizeof(keycode));
    memcpy(ascii_shift, shift, sizeof(shift));
    /* keycode name -> evdev code */
    for (size_t pos = 0; pos < keycodes_end; ++pos) {
        if (text[pos] != '<')
            continue;
        const size_t name_begin = pos + 1;
        size_t       name_end   = name_begin;
        while (name_end < keycodes_end && text[name_end] != '>' && text[name_end] != '\n')
            ++name_end;
        if (name_end >= keycodes_end || text[name_end] != '>')
            continue;
        const size_t value_begin = name_end + 1;
        size_t       cursor      = value_begin;
        while (cursor < keycodes_end && (text[cursor] == ' ' || text[cursor] == '\t'))
            ++cursor;
        if (cursor >= keycodes_end || text[cursor] != '=')
            continue;
        ++cursor;
        while (cursor < keycodes_end && (text[cursor] == ' ' || text[cursor] == '\t'))
            ++cursor;
        const size_t num_begin = cursor;
        uint32_t     value     = 0;
        while (cursor < keycodes_end && text[cursor] >= '0' && text[cursor] <= '9') {
            value = value * 10U + (uint32_t)(text[cursor] - '0');
            ++cursor;
        }
        if (cursor == num_begin || value < 8U || value > 255U)
            continue;
        /* remember the name -> evdev wire code (xkb keycode - 8) for the
         * symbols pass: wl_keyboard.key carries the evdev code. */
        ascii_alias(name_begin, name_end, value - 8U);
    }
    /* symbols: `key <NAME> { [ L1, L2, ... ] }` */
    for (size_t pos = keycodes_end; pos < symbols_end; ++pos) {
        if (memcmp(text + pos, "key", 3) != 0)
            continue;
        size_t cursor = pos + 3;
        while (cursor < symbols_end && (text[cursor] == ' ' || text[cursor] == '\t'))
            ++cursor;
        if (cursor >= symbols_end || text[cursor] != '<')
            continue;
        const size_t name_begin = cursor + 1;
        size_t       name_end   = name_begin;
        while (name_end < symbols_end && text[name_end] != '>' && text[name_end] != '\n')
            ++name_end;
        if (name_end >= symbols_end || text[name_end] != '>')
            continue;
        const uint32_t evdev = ascii_keycode_for(name_begin, name_end);
        if (evdev == 0)
            continue;
        /* find the bracketed keysym list */
        size_t list_begin = name_end;
        while (list_begin < symbols_end && text[list_begin] != '[' && text[list_begin] != ';')
            ++list_begin;
        if (list_begin >= symbols_end || text[list_begin] != '[')
            continue;
        size_t list_end = list_begin;
        while (list_end < symbols_end && text[list_end] != ']')
            ++list_end;
        if (list_end >= symbols_end)
            continue;
        /* split on commas; level 1 = first, level 2 = second */
        uint32_t level = 0;
        size_t   item  = list_begin + 1;
        for (size_t scan = list_begin + 1; scan <= list_end; ++scan) {
            if (scan != list_end && text[scan] != ',')
                continue;
            size_t sym_begin = item;
            size_t sym_end   = scan;
            while (sym_end > sym_begin && (text[sym_end - 1] == ' ' || text[sym_end - 1] == '\t'))
                --sym_end;
            while (sym_begin < sym_end && (text[sym_begin] == ' ' || text[sym_begin] == '\t'))
                ++sym_begin;
            if (sym_end > sym_begin && level < 2) {
                ascii_bind(text, sym_begin, sym_end, evdev, level == 0);
            }
            ++level;
            item = scan + 1;
        }
    }
}

/* Marker written into an extended keymap so a second pass (two shim copies
 * loaded in one process, or a keymap that already went through the addon)
 * returns the existing Unicode base instead of appending a second table. */
static const char kMarker[] = "trongdong-ebpf-unicode base=";

static int        existing_base(const char* text, size_t len, uint32_t* base) {
    const char* found = (const char*)memmem(text, len, kMarker, sizeof(kMarker) - 1);
    if (found == NULL)
        return 0;
    const char* cursor = found + sizeof(kMarker) - 1;
    const char* end    = text + len;
    uint32_t    value  = 0;
    int         digits = 0;
    while (cursor < end && *cursor >= '0' && *cursor <= '9') {
        value = value * 10U + (uint32_t)(*cursor - '0');
        ++cursor;
        ++digits;
    }
    if (digits == 0)
        return 0;
    *base = value;
    return 1;
}

int td_keymap_ascii_build(const char* text, size_t len, struct td_ascii_table* table) {
    if (table == NULL)
        return -1;
    memset(table->keycode, 0, sizeof(table->keycode));
    memset(table->shift, 0, sizeof(table->shift));
    ascii_text_base                    = text;
    unsigned char* const saved_keycode = ascii_keycode;
    unsigned char* const saved_shift   = ascii_shift;
    ascii_keycode                      = table->keycode;
    ascii_shift                        = table->shift;
    ascii_map(text, len);
    /* Usable when at least the letters resolved (check the built table
     * before restoring the global pointers). */
    const int ok  = table->keycode['a' - 0x20] != 0;
    ascii_keycode = saved_keycode;
    ascii_shift   = saved_shift;
    return ok ? 0 : -1;
}

void td_keymap_ascii_find(const struct td_ascii_table* table, uint32_t codepoint, uint32_t* evdev, int* shift) {
    if (evdev != NULL)
        *evdev = 0;
    if (shift != NULL)
        *shift = 0;
    if (table == NULL || codepoint < 0x20U || codepoint > 0x7EU)
        return;
    const size_t index = codepoint - 0x20U;
    if (table->keycode[index] == 0)
        return;
    if (evdev != NULL)
        *evdev = table->keycode[index];
    if (shift != NULL)
        *shift = table->shift[index];
}

void td_keymap_ascii_lookup(uint32_t codepoint, uint32_t* evdev, int* shift) {
    if (evdev != NULL)
        *evdev = 0;
    if (shift != NULL)
        *shift = 0;
    if (codepoint < 0x20U || codepoint > 0x7EU)
        return;
    const size_t index = codepoint - 0x20U;
    if (ascii_keycode[index] == 0)
        return;
    if (evdev != NULL)
        *evdev = ascii_keycode[index];
    if (shift != NULL)
        *shift = ascii_shift[index];
}

/* Uppercase Vietnamese counterpart of a lowercase codepoint.  The
 * Extended Additional block alternates upper/lower, while the Latin-1 and
 * Latin Extended-A Vietnamese letters need explicit pairs. */
static uint32_t td_ebpf_unicode_upper(uint32_t cp) {
    if (cp >= 0x1EA1U && cp <= 0x1EF9U && (cp & 1U) != 0U)
        return cp - 1U;
    switch (cp) {
    case 0x00E0U: return 0x00C0U;
    case 0x00E1U: return 0x00C1U;
    case 0x00E2U: return 0x00C2U;
    case 0x00E3U: return 0x00C3U;
    case 0x00E8U: return 0x00C8U;
    case 0x00E9U: return 0x00C9U;
    case 0x00EAU: return 0x00CAU;
    case 0x00ECU: return 0x00CCU;
    case 0x00EDU: return 0x00CDU;
    case 0x00F2U: return 0x00D2U;
    case 0x00F3U: return 0x00D3U;
    case 0x00F4U: return 0x00D4U;
    case 0x00F5U: return 0x00D5U;
    case 0x00F9U: return 0x00D9U;
    case 0x00FAU: return 0x00DAU;
    case 0x00FDU: return 0x00DDU;
    case 0x0103U: return 0x0102U;
    case 0x0111U: return 0x0110U;
    case 0x0129U: return 0x0128U;
    case 0x0169U: return 0x0168U;
    case 0x01A1U: return 0x01A0U;
    case 0x01B0U: return 0x01AFU;
    default: return 0;
    }
}

/* Collects the rebind targets: the highest bound keycodes within the
 * client-safe evdev range (200..248) — consumer/control keys typing does not
 * consume. Returns the count found (descending by evdev). */
static size_t rebind_targets(const char* text, size_t keycodes_end, size_t symbols_end, uint32_t* targets, size_t targets_max) {
    size_t count = 0;
    for (size_t pos = keycodes_end; pos < symbols_end;) {
        size_t line_end = pos;
        while (line_end < symbols_end && text[line_end] != '\n')
            ++line_end;
        size_t scan = pos;
        while (scan < line_end && (text[scan] == '\t' || text[scan] == ' '))
            ++scan;
        if (scan + 5 <= line_end && memcmp(text + scan, "key <", 5) == 0) {
            const size_t name_begin = scan + 5;
            size_t       name_end   = name_begin;
            while (name_end < line_end && text[name_end] != '>')
                ++name_end;
            if (name_end < line_end && text[name_end] == '>') {
                const uint32_t evdev = ascii_keycode_for(name_begin, name_end);
                if (evdev >= 8U && evdev <= 255U && evdev != 119U) {
                    size_t insert = 0;
                    while (insert < count && targets[insert] > evdev)
                        ++insert;
                    if (insert < targets_max) {
                        for (size_t j = count; j > insert; --j)
                            targets[j] = targets[j - 1];
                        targets[insert] = evdev;
                        if (count < targets_max)
                            ++count;
                    }
                }
            }
        }
        pos = line_end + 1;
    }
    return count;
}

static void add_rebind_target(uint32_t* targets, size_t* count, size_t max, uint32_t evdev) {
    if (evdev < 8U || evdev > 255U || evdev == 119U || *count >= max)
        return;
    for (size_t i = 0; i < *count; ++i)
        if (targets[i] == evdev)
            return;
    targets[(*count)++] = evdev;
}

/* Keycodes Chromium maps to a DomCode.  Chromium ignores evdev codes that
 * are absent from its DomCode table even when the XKB keymap binds them to a
 * Unicode keysym, so prefer these safe consumer/function keys for rebinds.
 * The list is ordered by preference (highest first). */
static const uint32_t kClientSafeTargets[] = {
    244U, 235U, 234U, 233U, 232U, 231U, 230U, 229U, 225U, 217U, 210U, 209U, 208U, 207U, 206U, 204U, 201U,
    194U, 193U, 192U, 191U, 190U, 189U, 188U, 187U, 186U, 185U, 184U, 183U,
    172U, 171U, 169U, 168U, 167U, 166U, 161U, 155U, 152U, 150U, 144U, 143U, 142U, 140U, 138U, 137U, 136U,
    135U, 134U, 133U, 132U, 131U, 129U, 128U, 127U, 124U, 116U, 115U, 114U, 113U,
    88U, 87U, 68U, 67U, 66U, 65U, 64U, 63U, 62U, 61U, 60U, 59U,
};

int td_keymap_client_safe_evdev(uint32_t evdev) {
    for (size_t i = 0; i < sizeof(kClientSafeTargets) / sizeof(kClientSafeTargets[0]); ++i)
        if (kClientSafeTargets[i] == evdev)
            return 1;
    return 0;
}

static int build_with_keys(const char* text, size_t len, char** out, size_t* out_len, uint32_t* out_base, struct td_rebind_table* rebinds, const char* const* user_keys,
                           size_t user_keys_count, int mode) {
    if (rebinds != NULL)
        memset(rebinds, 0, sizeof(*rebinds));
    if (mode == TD_KEYMAP_MODE_REBIND) {
        if (text == NULL || out == NULL || out_len == NULL || out_base == NULL)
            return -1;
        ascii_map(text, len);
        char* copy = (char*)malloc(len == 0 ? 1 : len);
        if (copy == NULL)
            return -1;
        memcpy(copy, text, len);
        *out      = copy;
        *out_len  = len;
        *out_base = 0;
        if (rebinds == NULL)
            return 0;
    } else {
        const int rc = td_keymap_add_unicode(text, len, out, out_len, out_base);
        if (rc != 0 || rebinds == NULL || *out == NULL)
            return rc;
        if (mode == TD_KEYMAP_MODE_EXTENDED)
            return 0;
    }
    /* Rebind the non-ASCII table codepoints onto in-range targets. The
     * targets are DECLARED keycodes (keycodes section) — a declared but
     * unbound keycode is ideal: nothing to break. The alias table built by
     * ascii_map points at the stock text, and name offsets are relative to
     * that base. */
    const size_t stock_keycodes_end = section_end(text, len, "xkb_keycodes");
    const size_t stock_symbols_end  = section_end(text, len, "xkb_symbols");
    if (stock_keycodes_end == 0 || stock_symbols_end == 0)
        return 0; /* stock text without rebinds */
    /* Targets: declared in-range keycodes that the symbols section does NOT
     * bind — rebinding them changes nothing for normal typing. */
    unsigned char bound[256];
    memset(bound, 0, sizeof(bound));
    (void)rebind_targets(text, stock_keycodes_end, stock_symbols_end, NULL, 0); /* warm the parse path; selection happens below */
    uint32_t targets[TD_EBPF_REBIND_COUNT];
    size_t   target_count = 0;
    if (user_keys != NULL && user_keys_count != 0U) {
        /* The user picked the sacrificed keys by xkb name; resolve each name
         * through the keycodes section and keep the in-range ones. */
        for (size_t k = 0; k < user_keys_count && target_count < TD_EBPF_REBIND_COUNT; ++k) {
            const size_t name_len = strlen(user_keys[k]);
            if (name_len == 0U)
                continue;
            for (size_t pos = 0; pos < stock_keycodes_end;) {
                size_t line_end = pos;
                while (line_end < stock_keycodes_end && text[line_end] != '\n')
                    ++line_end;
                size_t scan = pos;
                while (scan < line_end && (text[scan] == '\t' || text[scan] == ' '))
                    ++scan;
                if (scan < line_end && text[scan] == '<') {
                    const size_t name_begin = scan + 1;
                    size_t       name_end   = name_begin;
                    while (name_end < line_end && text[name_end] != '>')
                        ++name_end;
                    if (name_end < line_end && text[name_end] == '>' && (size_t)(name_end - name_begin) == name_len &&
                        memcmp(text + name_begin, user_keys[k], name_len) == 0) { // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
                        uint32_t     evdev = 0;
                        const size_t eq =
                            memchr(text + name_end, '=', line_end - name_end) != NULL ? (size_t)((const char*)memchr(text + name_end, '=', line_end - name_end) - text) : 0;
                        if (eq != 0 && eq < line_end) {
                            size_t digits = eq + 1;
                            while (digits < line_end && (text[digits] == ' ' || text[digits] == '\t'))
                                ++digits;
                            evdev = digits < line_end ? (uint32_t)strtoul(text + digits, NULL, 10) - 8U : 0;
                        }
                        if (evdev >= 8U && evdev <= 255U && evdev != 119U) {
                            int duplicate = 0;
                            for (size_t t = 0; t < target_count; ++t)
                                if (targets[t] == evdev)
                                    duplicate = 1;
                            if (!duplicate)
                                targets[target_count++] = evdev;
                        }
                        break;
                    }
                }
                pos = line_end + 1;
            }
        }
    } else {
        bool declared[256] = {false};
        for (size_t pos = 0; pos < stock_keycodes_end;) {
            size_t line_end = pos;
            while (line_end < stock_keycodes_end && text[line_end] != '\n')
                ++line_end;
            size_t scan = pos;
            while (scan < line_end && (text[scan] == '\t' || text[scan] == ' '))
                ++scan;
            if (scan < line_end && text[scan] == '<') {
                const size_t name_begin = scan + 1;
                size_t       name_end   = name_begin;
                while (name_end < line_end && text[name_end] != '>')
                    ++name_end;
                if (name_end < line_end && text[name_end] == '>') {
                    const size_t eq = memchr(text + name_end, '=', line_end - name_end) != NULL
                                          ? (size_t)((const char*)memchr(text + name_end, '=', line_end - name_end) - text)
                                          : 0;
                    if (eq != 0 && eq < line_end) {
                        size_t digits = eq + 1;
                        while (digits < line_end && (text[digits] == ' ' || text[digits] == '\t'))
                            ++digits;
                        const uint32_t evdev = digits < line_end ? (uint32_t)strtoul(text + digits, NULL, 10) - 8U : 0;
                        if (evdev >= 8U && evdev <= 255U && evdev != 119U)
                            declared[evdev] = true;
                    }
                }
            }
            pos = line_end + 1;
        }
        for (size_t i = 0; i < sizeof(kClientSafeTargets) / sizeof(kClientSafeTargets[0]); ++i) {
            const uint32_t evdev = kClientSafeTargets[i];
            if (declared[evdev])
                add_rebind_target(targets, &target_count, TD_EBPF_REBIND_COUNT, evdev);
        }
        for (uint32_t evdev = 255U; evdev >= 8U; --evdev) {
            if (declared[evdev])
                add_rebind_target(targets, &target_count, TD_EBPF_REBIND_COUNT, evdev);
            if (evdev == 8U)
                break;
        }
    }
    if (target_count == 0)
        return 0;
    /* Vietnamese lowercase codepoints paired with their uppercase form: one
     * sacrificed key carries both (level 1 = lowercase, level 2 = Shift).
     * Other scripts keep the extended keycodes (clients that accept them). */
    uint32_t      codepoints[TD_EBPF_REBIND_COUNT];
    unsigned char shifts[TD_EBPF_REBIND_COUNT];
    size_t        cp_count = 0;
    /* Đ/đ first: the core letter must never be the pair dropped when the
     * target pool runs out. */
    codepoints[cp_count] = 0x111U;
    shifts[cp_count]     = 0;
    ++cp_count;
    codepoints[cp_count] = 0x110U;
    shifts[cp_count]     = 1;
    ++cp_count;
    for (uint32_t i = 0; i < TD_EBPF_UNICODE_COUNT && cp_count < TD_EBPF_REBIND_COUNT; ++i) {
        const uint32_t cp = td_ebpf_unicode_codepoints[i];
        if (cp < 0x80U || (cp >= 0x0300U && cp <= 0x0323U))
            continue;
        /* Every lowercase Vietnamese letter starts a (lower, upper) pair;
         * uppercase entries and the combining marks are handled by their
         * lowercase / explicit pass below. */
        const uint32_t upper = td_ebpf_unicode_upper(cp);
        if (upper == 0U)
            continue;
        int seen = 0;
        for (size_t j = 0; j < cp_count; ++j)
            if (codepoints[j] == cp)
                seen = 1;
        if (!seen) {
            codepoints[cp_count] = cp;
            shifts[cp_count]     = 0;
            ++cp_count;
        }
        if (cp_count < TD_EBPF_REBIND_COUNT) {
            int useen = 0;
            for (size_t j = 0; j < cp_count; ++j)
                if (codepoints[j] == upper)
                    useen = 1;
            if (!useen) {
                codepoints[cp_count] = upper;
                shifts[cp_count]     = 1;
                ++cp_count;
            }
        }
    }
    /* Đ/đ sit outside the alternating block: pair them the same way. */
    {
        int dseen = 0;
        for (size_t j = 0; j < cp_count; ++j)
            if (codepoints[j] == 0x111U)
                dseen = 1;
        if (!dseen && cp_count + 2 <= TD_EBPF_REBIND_COUNT) {
            codepoints[cp_count] = 0x111U;
            shifts[cp_count]     = 0;
            ++cp_count;
            codepoints[cp_count] = 0x110U;
            shifts[cp_count]     = 1;
            ++cp_count;
        }
    }
    /* Unicode NFD output emits Vietnamese letters as an ASCII base followed
     * by combining marks in U+0300..U+0323.  Pack two marks per sacrificed key
     * (level 1 = first, level 2 = Shift = second) so clients that ignore the
     * extended keycodes can still type decomposed text.  Leave the remaining
     * precomposed coverage untouched when a layout has very few spare keys. */
    {
        static const uint32_t kCombiningMarks[] = {
            0x0300U, 0x0301U, 0x0302U, 0x0303U, 0x0306U, 0x0309U, 0x031BU, 0x0323U,
        };
        const size_t basePairs = (cp_count + 1) / 2;
        size_t       spare     = target_count > basePairs ? target_count - basePairs : 0;
        for (size_t i = 0; i < sizeof(kCombiningMarks) / sizeof(kCombiningMarks[0]) && spare > 0; i += 2) {
            if (cp_count + 2 > TD_EBPF_REBIND_COUNT)
                break;
            codepoints[cp_count] = kCombiningMarks[i];
            shifts[cp_count]     = 0;
            ++cp_count;
            codepoints[cp_count] = kCombiningMarks[i + 1];
            shifts[cp_count]     = 1;
            ++cp_count;
            --spare;
        }
    }
    if (cp_count == 0)
        return 0;
    /* Each target key hosts one (lower, upper) pair. */
    const size_t pairs = (cp_count + 1) / 2;
    if (pairs > target_count) {
        fprintf(stderr, "trongdong-keymap: layout offers %zu sacrifice keys for %zu pairs; refusing partial coverage\n", target_count, pairs);
        free(*out);
        *out     = NULL;
        *out_len = 0;
        if (out_base != NULL)
            *out_base = 0;
        return -1;
    }
    const size_t use             = pairs;
    const size_t ext_symbols_end = section_end(*out, *out_len, "xkb_symbols");
    if (ext_symbols_end == 0)
        return 0;
    /* The keycode declarations must go into the keycodes section, before its
     * closing brace; the bindings go into the symbols section. */
    const size_t ext_keycodes_end = section_end(*out, *out_len, "xkb_keycodes");
    if (ext_keycodes_end == 0)
        return 0;
    struct buffer buffer = {0};
    char          line[96];
    append(&buffer, *out, ext_keycodes_end);
    for (size_t i = 0; i < use; ++i)
        snprintf(line, sizeof(line), "\t<RB%zu> = %u;\n", i, targets[i] + 8U), append_text(&buffer, line);
    append(&buffer, *out + ext_keycodes_end, ext_symbols_end - ext_keycodes_end);
    for (size_t i = 0; i < use; ++i) {
        /* One key hosts a (lowercase, uppercase) pair: level 1 = lowercase,
         * level 2 = Shift. The pair's codepoints sit at 2i and 2i+1. */
        const uint32_t lower = codepoints[2 * i];
        const uint32_t upper = (2 * i + 1 < cp_count && shifts[2 * i + 1] != 0U) ? codepoints[2 * i + 1] : lower;
        if (upper != lower)
            snprintf(line, sizeof(line), "\tkey <RB%zu> { [ U%04X, U%04X ] };\n", i, lower, upper);
        else
            snprintf(line, sizeof(line), "\tkey <RB%zu> { [ U%04X ] };\n", i, lower);
        append_text(&buffer, line);
        rebinds->codepoints[2 * i] = lower;
        rebinds->evdevs[2 * i]     = targets[i];
        rebinds->shifts[2 * i]     = 0;
        if (upper != lower && 2 * i + 1 < TD_EBPF_REBIND_COUNT) {
            rebinds->codepoints[2 * i + 1] = upper;
            rebinds->evdevs[2 * i + 1]     = targets[i];
            rebinds->shifts[2 * i + 1]     = 1;
        }
    }
    append(&buffer, *out + ext_symbols_end, *out_len - ext_symbols_end);
    if (buffer.failed) {
        free(buffer.data);
        return -1;
    }
    free(*out);
    *out     = buffer.data;
    *out_len = buffer.length;
    return 0;
}

int td_keymap_build_mode(const char* text, size_t len, char** out, size_t* out_len, uint32_t* out_base, struct td_rebind_table* rebinds, int mode) {
    return build_with_keys(text, len, out, out_len, out_base, rebinds, NULL, 0, mode);
}

int td_keymap_build(const char* text, size_t len, char** out, size_t* out_len, uint32_t* out_base, struct td_rebind_table* rebinds) {
    return td_keymap_build_mode(text, len, out, out_len, out_base, rebinds, TD_KEYMAP_MODE_HYBRID);
}

int td_keymap_build_user_mode(const char* text, size_t len, char** out, size_t* out_len, uint32_t* out_base, struct td_rebind_table* rebinds, const char* const* keys,
                            size_t keys_count, int mode) {
    return build_with_keys(text, len, out, out_len, out_base, rebinds, keys, keys_count, mode);
}

int td_keymap_build_user(const char* text, size_t len, char** out, size_t* out_len, uint32_t* out_base, struct td_rebind_table* rebinds, const char* const* keys,
                            size_t keys_count) {
    return td_keymap_build_user_mode(text, len, out, out_len, out_base, rebinds, keys, keys_count, TD_KEYMAP_MODE_HYBRID);
}

uint32_t td_keymap_rebind_find(const struct td_rebind_table* table, uint32_t codepoint) {
    if (table == NULL)
        return 0;
    for (int i = 0; i < TD_EBPF_REBIND_COUNT; ++i)
        if (table->codepoints[i] == codepoint)
            return table->evdevs[i];
    return 0;
}

int td_keymap_add_unicode(const char* text, size_t len, char** out, size_t* out_len, uint32_t* out_base) {
    if (text == NULL || out == NULL || out_len == NULL || out_base == NULL)
        return -1;
    uint32_t existing = 0;
    if (existing_base(text, len, &existing)) {
        /* The ASCII routing table is parsed from the keymap text either way:
         * the injector needs it even when the table is already present. */
        ascii_map(text, len);
        char* copy = (char*)malloc(len == 0 ? 1 : len);
        if (copy == NULL)
            return -1;
        memcpy(copy, text, len);
        *out      = copy;
        *out_len  = len;
        *out_base = existing;
        return 0;
    }
    const size_t keycodes_end = section_end(text, len, "xkb_keycodes");
    const size_t symbols_end  = section_end(text, len, "xkb_symbols");
    if (keycodes_end == 0 || symbols_end == 0)
        return -1;

    uint32_t maximum     = 0;
    size_t   value_begin = 0;
    size_t   value_end   = 0;
    if (!keymap_maximum(text, keycodes_end, &maximum, &value_begin, &value_end))
        return -1;
    ascii_map(text, len);
    const uint32_t base        = maximum + 1U;
    const uint32_t new_maximum = base + TD_EBPF_UNICODE_COUNT - 1U;

    struct buffer  buffer = {0};
    char           line[64];
    /* Up to the old maximum value, the new value, then the rest of the
     * keycodes section with the new keycode declarations. */
    append(&buffer, text, value_begin);
    snprintf(line, sizeof(line), "%u", new_maximum);
    append_text(&buffer, line);
    append(&buffer, text + value_end, keycodes_end - value_end);
    snprintf(line, sizeof(line), "\t// %s%u\n", kMarker, base);
    append_text(&buffer, line);
    /* ASCII routing table: the emit path types ASCII through stock keycodes
     * (clients such as Chromium ignore keycodes outside their built-in evdev
     * table). Record the keycode and shift level for each ASCII character so
     * the injector honours the active layout instead of assuming QWERTY. */
    for (uint32_t cp = 0x20U; cp <= 0x7EU; ++cp) {
        snprintf(line, sizeof(line), "\t// trongdong-ebpf-ascii %u=%u,%u\n", cp, ascii_keycode[cp - 0x20U], ascii_shift[cp - 0x20U]);
        append_text(&buffer, line);
    }
    for (uint32_t i = 0; i < TD_EBPF_UNICODE_COUNT; ++i) {
        snprintf(line, sizeof(line), "\t<U%u> = %u;\n", base + i, base + i);
        append_text(&buffer, line);
    }
    /* Up to the symbols closing brace, then the new bindings. */
    append(&buffer, text + keycodes_end, symbols_end - keycodes_end);
    for (uint32_t i = 0; i < TD_EBPF_UNICODE_COUNT; ++i) {
        snprintf(line, sizeof(line), "\tkey <U%u> { [ U%04X ] };\n", base + i, td_ebpf_unicode_codepoints[i]);
        append_text(&buffer, line);
    }
    append(&buffer, text + symbols_end, len - symbols_end);
    if (buffer.failed) {
        free(buffer.data);
        return -1;
    }

    *out      = buffer.data;
    *out_len  = buffer.length;
    *out_base = base;
    return 0;
}

/* Rebind implementation: targets are the highest bound keycodes within the
 * client-safe evdev range (200..248) — consumer/control keys typing does not
 * consume. */

size_t td_keymap_section_end(const char* text, size_t len, const char* name) {
    return section_end(text, len, name);
}
