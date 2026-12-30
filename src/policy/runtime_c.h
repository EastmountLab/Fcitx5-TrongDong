/* SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef TRONGDONG_POLICY_RUNTIME_C_H
#define TRONGDONG_POLICY_RUNTIME_C_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define TD_C_WITH_DIRECT (TD_WITH_EBPF || TD_WITH_UINPUT)
typedef struct TdEngine TdEngine;
typedef struct TdContext TdContext;
typedef struct {
    const char* data;
    size_t len;
} TdBytes;
typedef struct {
    uint8_t mode, map, pending, spell, restore, modern, grapheme, nfd;
    uint8_t macros_auto, suggestions, free_marking, auto_segment, common_dictionary, foreign_onset;
#if TD_C_WITH_DIRECT
    uint8_t codec, fallback;
#else
    uint8_t codec;
#endif
    TdBytes custom, lexicon, app_profiles, import_path, export_path, dictionary_path,
        dictionary_override;
} TdConfig;
typedef struct {
    TdBytes app, surrounding;
    uint32_t cursor, anchor, flags;
    uint64_t surrounding_revision;
} TdFrame;
enum {
    TD_C_FOCUS = 1,
    TD_C_PREEDIT = 2,
    TD_C_SURROUNDING = 4,
    TD_C_COMMIT_CURSOR = 32,
    TD_C_DELETE_SELECTION = 64
};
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
    uint8_t consume, surrounding_edit, wait_snapshot, replace_selection, internal_surrounding;
#if TD_WITH_EBPF
    uint8_t from_ebpf;
#endif
#if TD_WITH_UINPUT
    uint8_t from_uinput;
#endif
    uint32_t erase_after, commit_cursor;
    char commit[4097], preedit[1537], suggestions[8192];
} TdPlan;
TdEngine* td_c_engine_new(void);
void td_c_engine_free(TdEngine*);
int td_c_engine_configure(TdEngine*, const TdConfig*);
TdContext* td_c_context_new(void);
void td_c_context_free(TdContext*);
void td_c_context_reset(TdContext*);
int td_c_step(TdEngine*, TdContext*, const TdFrame*, uint32_t, TdPlan*);
int td_c_choose_mode(TdEngine*, TdContext*, const TdFrame*, uint8_t);
uint8_t td_c_codec(const TdEngine*, const TdFrame*);
#ifdef __cplusplus
}
#endif
#endif
