/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "ebpf/keymap-c.h"
#include "auto-keymap/unicode-table.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct buffer {
    char* data;
    size_t length;
    size_t capacity;
    int failed;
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
        buffer->data = grown;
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
    size_t pos = 0;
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
static int keymap_maximum(const char* text, size_t section_end_pos, uint32_t* maximum,
                          size_t* value_begin, size_t* value_end) {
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
        uint32_t value = 0;
        while (cursor < section_end_pos && text[cursor] >= '0' && text[cursor] <= '9') {
            value = (value * 10U) + (uint32_t)(text[cursor] - '0');
            ++cursor;
        }
        if (cursor > begin) {
            *maximum = value;
            *value_begin = begin;
            *value_end = cursor;
            return 1;
        }
    }
    return 0;
}

/* Alias table: keycode names seen in the keycodes section. */
#define ASCII_ALIAS_MAX 512
struct ascii_alias_entry {
    char name[16];
    uint32_t evdev;
};
static struct ascii_alias_entry ascii_aliases[ASCII_ALIAS_MAX];
static size_t ascii_alias_count;
static const char* ascii_text_base;
static uint32_t ascii_keycode_storage[0x5F];
static unsigned char ascii_shift_storage[0x5F];
static uint32_t* ascii_keycode = ascii_keycode_storage;
static unsigned char* ascii_shift = ascii_shift_storage;

static void ascii_alias(size_t name_begin, size_t name_end, uint32_t evdev) {
    if (ascii_alias_count >= ASCII_ALIAS_MAX)
        return;
    const size_t n = name_end - name_begin;
    if (n == 0 || n >= sizeof(ascii_aliases[0].name))
        return;
    struct ascii_alias_entry* slot = &ascii_aliases[ascii_alias_count++];
    memcpy(slot->name, ascii_text_base + name_begin, n);
    slot->name[n] = 0;
    slot->evdev = evdev;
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
static void ascii_bind(const char* text, size_t sym_begin, size_t sym_end, uint32_t evdev,
                       int level1) {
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
        char* end = NULL;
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
            uint32_t cp;
        } table[] = {
            {"space", 0x20},      {"exclam", 0x21},       {"quotedbl", 0x22},
            {"numbersign", 0x23}, {"dollar", 0x24},       {"percent", 0x25},
            {"ampersand", 0x26},  {"apostrophe", 0x27},   {"parenleft", 0x28},
            {"parenright", 0x29}, {"asterisk", 0x2A},     {"plus", 0x2B},
            {"comma", 0x2C},      {"minus", 0x2D},        {"period", 0x2E},
            {"slash", 0x2F},      {"colon", 0x3A},        {"semicolon", 0x3B},
            {"less", 0x3C},       {"equal", 0x3D},        {"greater", 0x3E},
            {"question", 0x3F},   {"at", 0x40},           {"bracketleft", 0x5B},
            {"backslash", 0x5C},  {"bracketright", 0x5D}, {"asciicircum", 0x5E},
            {"underscore", 0x5F}, {"grave", 0x60},        {"braceleft", 0x7B},
            {"bar", 0x7C},        {"braceright", 0x7D},   {"asciitilde", 0x7E},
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
            ascii_keycode[index] = evdev;
            ascii_shift[index] = 0;
        }
    } else if (ascii_shift[index] == 0 && ascii_keycode[index] == 0) {
        /* No level-1 binding yet: remember the shifted one. */
        ascii_keycode[index] = evdev;
        ascii_shift[index] = 1;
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
    uint32_t keycode[0x5F];
    unsigned char shift[0x5F];
    memset(keycode, 0, sizeof(keycode));
    memset(shift, 0, sizeof(shift));
    ascii_text_base = text;
    uint32_t* const saved_keycode = ascii_keycode;
    unsigned char* const saved_shift = ascii_shift;
    ascii_keycode = keycode;
    ascii_shift = shift;
    const size_t keycodes_end = section_end(text, len, "xkb_keycodes");
    const size_t symbols_end = section_end(text, len, "xkb_symbols");
    ascii_keycode = saved_keycode;
    ascii_shift = saved_shift;
    if (keycodes_end == 0 || symbols_end == 0)
        return;
    memcpy(ascii_keycode, keycode, sizeof(keycode));
    memcpy(ascii_shift, shift, sizeof(shift));
    /* keycode name -> evdev code */
    for (size_t pos = 0; pos < keycodes_end; ++pos) {
        if (text[pos] != '<')
            continue;
        const size_t name_begin = pos + 1;
        size_t name_end = name_begin;
        while (name_end < keycodes_end && text[name_end] != '>' && text[name_end] != '\n')
            ++name_end;
        if (name_end >= keycodes_end || text[name_end] != '>')
            continue;
        const size_t value_begin = name_end + 1;
        size_t cursor = value_begin;
        while (cursor < keycodes_end && (text[cursor] == ' ' || text[cursor] == '\t'))
            ++cursor;
        if (cursor >= keycodes_end || text[cursor] != '=')
            continue;
        ++cursor;
        while (cursor < keycodes_end && (text[cursor] == ' ' || text[cursor] == '\t'))
            ++cursor;
        const size_t num_begin = cursor;
        uint32_t value = 0;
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
        size_t name_end = name_begin;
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
        size_t item = list_begin + 1;
        for (size_t scan = list_begin + 1; scan <= list_end; ++scan) {
            if (scan != list_end && text[scan] != ',')
                continue;
            size_t sym_begin = item;
            size_t sym_end = scan;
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

/* Marker written into an extended keymap so a second pass (a keymap that
 * already went through the daemon) returns the existing base instead of
 * appending a second table.  The codec id and inventory count are part of the
 * marker: the same base keymap extended for another codec is a different
 * inventory and must not reuse the old base. */
static const char kMarker[] = "trongdong-ebpf-inventory codec=";

static int parse_uint(const char* text, size_t len, size_t* pos, uint32_t* out) {
    size_t cursor = *pos;
    uint32_t value = 0;
    int digits = 0;
    while (cursor < len && text[cursor] >= '0' && text[cursor] <= '9') {
        value = value * 10U + (uint32_t)(text[cursor] - '0');
        ++cursor;
        ++digits;
    }
    if (digits == 0)
        return 0;
    *pos = cursor;
    *out = value;
    return 1;
}

static int existing_inventory(const char* text, size_t len, uint32_t* codec, uint32_t* count,
                              uint32_t* base) {
    const char* found = (const char*)memmem(text, len, kMarker, sizeof(kMarker) - 1);
    if (found == NULL)
        return 0;
    size_t pos = (size_t)(found - text) + sizeof(kMarker) - 1;
    uint32_t parsedCodec = 0;
    uint32_t parsedCount = 0;
    uint32_t parsedBase = 0;
    if (!parse_uint(text, len, &pos, &parsedCodec))
        return 0;
    if (pos + 7 > len || memcmp(text + pos, " count=", 7) != 0)
        return 0;
    pos += 7;
    if (!parse_uint(text, len, &pos, &parsedCount))
        return 0;
    if (pos + 6 > len || memcmp(text + pos, " base=", 6) != 0)
        return 0;
    pos += 6;
    if (!parse_uint(text, len, &pos, &parsedBase))
        return 0;
    *codec = parsedCodec;
    *count = parsedCount;
    *base = parsedBase;
    return 1;
}

int td_keymap_ascii_build(const char* text, size_t len, struct td_ascii_table* table) {
    if (table == NULL)
        return -1;
    memset(table->keycode, 0, sizeof(table->keycode));
    memset(table->shift, 0, sizeof(table->shift));
    ascii_text_base = text;
    uint32_t* const saved_keycode = ascii_keycode;
    unsigned char* const saved_shift = ascii_shift;
    ascii_keycode = table->keycode;
    ascii_shift = table->shift;
    ascii_map(text, len);
    /* Usable when at least the letters resolved (check the built table
     * before restoring the global pointers). */
    const int ok = table->keycode['a' - 0x20] != 0;
    ascii_keycode = saved_keycode;
    ascii_shift = saved_shift;
    return ok ? 0 : -1;
}

void td_keymap_ascii_find(const struct td_ascii_table* table, uint32_t codepoint, uint32_t* evdev,
                          int* shift) {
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

uint32_t td_keymap_rebind_find(const struct td_rebind_table* table, uint32_t codepoint) {
    if (table == NULL)
        return 0;
    const uint32_t count =
        table->count > TD_CODEC_INVENTORY_MAX ? TD_CODEC_INVENTORY_MAX : table->count;
    for (uint32_t i = 0; i < count; ++i)
        if (table->codepoints[i] == codepoint)
            return table->evdevs[i];
    return 0;
}

int td_keymap_add_inventory(const char* text, size_t len, const uint32_t* codepoints, size_t count,
                            uint32_t codec, char** out, size_t* out_len, uint32_t* out_base) {
    if (text == NULL || out == NULL || out_len == NULL || out_base == NULL || codepoints == NULL ||
        count == 0U || count > TD_CODEC_INVENTORY_MAX)
        return -1;
    uint32_t existingCodec = 0;
    uint32_t existingCount = 0;
    uint32_t existing = 0;
    if (existing_inventory(text, len, &existingCodec, &existingCount, &existing)) {
        if (existingCodec != codec || existingCount != count)
            return -1;
        /* The ASCII routing table is parsed from the keymap text either way:
         * the injector needs it even when the table is already present. */
        ascii_map(text, len);
        char* copy = (char*)malloc(len == 0 ? 1 : len);
        if (copy == NULL)
            return -1;
        memcpy(copy, text, len);
        *out = copy;
        *out_len = len;
        *out_base = existing;
        return 0;
    }
    const size_t keycodes_end = section_end(text, len, "xkb_keycodes");
    const size_t symbols_end = section_end(text, len, "xkb_symbols");
    if (keycodes_end == 0 || symbols_end == 0)
        return -1;

    uint32_t maximum = 0;
    size_t value_begin = 0;
    size_t value_end = 0;
    if (!keymap_maximum(text, keycodes_end, &maximum, &value_begin, &value_end))
        return -1;
    ascii_map(text, len);
    const uint32_t base = maximum + 1U;
    if (base > UINT32_MAX - (uint32_t)count + 1U)
        return -1;
    const uint32_t new_maximum = base + (uint32_t)count - 1U;

    struct buffer buffer = {0};
    char line[128];
    /* Up to the old maximum value, the new value, then the rest of the
     * keycodes section with the new keycode declarations. */
    append(&buffer, text, value_begin);
    snprintf(line, sizeof(line), "%u", new_maximum);
    append_text(&buffer, line);
    append(&buffer, text + value_end, keycodes_end - value_end);
    snprintf(line, sizeof(line), "\t// %s%u count=%zu base=%u\n", kMarker, codec, count, base);
    append_text(&buffer, line);
    /* ASCII routing table: the emit path types ASCII through stock keycodes
     * (clients such as Chromium ignore keycodes outside their built-in evdev
     * table). Record the keycode and shift level for each ASCII character so
     * the injector honours the active layout instead of assuming QWERTY. */
    for (uint32_t cp = 0x20U; cp <= 0x7EU; ++cp) {
        snprintf(line, sizeof(line), "\t// trongdong-ebpf-ascii %u=%u,%u\n", cp,
                 ascii_keycode[cp - 0x20U], ascii_shift[cp - 0x20U]);
        append_text(&buffer, line);
    }
    for (uint32_t i = 0; i < (uint32_t)count; ++i) {
        snprintf(line, sizeof(line), "\t<U%u> = %u;\n", base + i, base + i);
        append_text(&buffer, line);
    }
    /* Up to the symbols closing brace, then the new bindings. */
    append(&buffer, text + keycodes_end, symbols_end - keycodes_end);
    for (uint32_t i = 0; i < (uint32_t)count; ++i) {
        snprintf(line, sizeof(line), "\tkey <U%u> { [ U%04X ] };\n", base + i, codepoints[i]);
        append_text(&buffer, line);
    }
    append(&buffer, text + symbols_end, len - symbols_end);
    if (buffer.failed) {
        free(buffer.data);
        return -1;
    }

    *out = buffer.data;
    *out_len = buffer.length;
    *out_base = base;
    return 0;
}

int td_keymap_add_unicode(const char* text, size_t len, char** out, size_t* out_len,
                          uint32_t* out_base) {
    return td_keymap_add_inventory(text, len, td_ebpf_unicode_codepoints, TD_EBPF_UNICODE_COUNT,
                                   TD_CODEC_UNICODE, out, out_len, out_base);
}
