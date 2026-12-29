/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef TRONGDONG_POLICY_RUNTIME_HPP
#define TRONGDONG_POLICY_RUNTIME_HPP
#include <stddef.h>
#include <stdint.h>

#define TD_WITH_DIRECT (TD_WITH_EBPF || TD_WITH_UINPUT)
typedef struct TdEngine TdEngine;
typedef struct TdContext TdContext;
typedef struct {
    const char* data;
    size_t len;
} TdBytes;
typedef struct {
    uint8_t mode, map, pending, spell, restore, modern, grapheme, nfd;
    uint8_t macros_auto, suggestions, allow_private_input;
    uint8_t free_marking, auto_segment, common_dictionary, foreign_onset;
#if TD_WITH_DIRECT
    uint8_t codec, fallback;
#else
    uint8_t codec;
#endif
    TdBytes custom, lexicon, app_profiles, import_path, export_path, dictionary_path, dictionary_override;
} TdConfig;
enum {
    TD_FOCUS = 1,
    TD_PREEDIT = 2,
    TD_SURROUNDING = 4,
    TD_SENSITIVE = 8,
    TD_SERIAL_ECHO = 16,
    TD_COMMIT_CURSOR = 32,
    TD_DELETE_SELECTION = 64,
    TD_ANDROID_EDITOR = 512,
#if TD_WITH_DIRECT
    TD_DAEMON_UNAVAILABLE = 128
#endif
};
typedef struct {
    TdBytes app, surrounding;
    uint32_t cursor, anchor, flags;
    uint64_t surrounding_revision;
} TdFrame;
enum {
    TD_FLUSH = 0,
    TD_ESCAPE = 256,
    TD_RAW = 257,
    TD_MACRO = 258,
    TD_SETTLE = 259,
    TD_DISCARD = 260,
    TD_RAW_ESCAPE = 264,
    TD_SUGGEST_1 = 512,
    TD_SUGGEST_2,
    TD_SUGGEST_3,
    TD_SUGGEST_END = 768
};
typedef struct {
    uint32_t erase, commit_len, preedit_len, suggestions_len;
    uint8_t consume, surrounding_edit, wait_snapshot, replace_selection;
#if TD_WITH_EBPF
    uint8_t from_ebpf;
#endif
#if TD_WITH_UINPUT
    uint8_t from_uinput;
#endif
    uint32_t erase_after, commit_cursor;
    char commit[4097], preedit[1537], suggestions[8192];
} TdPlan;
TdEngine* td_engine_new(void);
void td_engine_free(TdEngine*);
int td_engine_configure(TdEngine*, const TdConfig*);
TdBytes td_engine_error(const TdEngine*);
TdBytes td_engine_lexicon(const TdEngine*);
bool td_allows_private_input(const TdEngine*, TdBytes app);
TdContext* td_context_new(void);
void td_context_free(TdContext*);
void td_context_reset(TdContext*);
enum class TdEchoState { Ready, Waiting, Conflict };
TdEchoState td_echo_state(const TdEngine*, const TdContext*, const TdFrame*);
bool td_defer_pending_reset(const TdEngine*, const TdContext*, const TdFrame*);
uint8_t td_mode(const TdEngine*, const TdContext*, const TdFrame*);
uint8_t td_lane(const TdEngine*, const TdContext*, const TdFrame*);
int td_choose_mode(TdEngine*, TdContext*, const TdFrame*, uint8_t);
uint8_t td_codec(const TdEngine*, const TdFrame*);
int td_choose_codec(TdEngine*, const TdFrame*, uint8_t);
enum {
    TD_MODE_EBPF = 2,
#if TD_WITH_EBPF
    TD_MODE_UINPUT = 3,
#else
    TD_MODE_UINPUT = 2,
#endif
    TD_MODE_CYCLE = 254,
    TD_MODE_INHERIT = 255
};
void td_observe(const TdEngine*, TdContext*, const TdFrame*);
int td_step_bridge(TdEngine*, TdContext*, const TdFrame*, uint32_t, TdPlan*);
#endif
