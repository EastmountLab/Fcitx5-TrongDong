/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Shared memory ring between the fcitx5 addon (producer) and the eBPF
 * daemon (consumer), plain C so both sides can include it.
 *
 * Layout: one control block, one policy block, then TD_EBPF_SHM_SLOTS
 * request slots.  A slot is owned by the producer from EMPTY -> WRITING,
 * then published as PENDING.  The daemon claims PENDING -> CLAIMED, runs
 * the request, and publishes DONE/CANCELLED/FAILED.  The producer recycles
 * the slot only after observing a terminal state.  All cross-process
 * synchronization uses process-shared futexes (FUTEX_WAIT/FUTEX_WAKE, never
 * the PRIVATE variants).
 */
#pragma once
#include <stdint.h>

#define TD_EBPF_SHM_MAGIC 0x54524447U /* "TRDG" */
#define TD_EBPF_SHM_VERSION 8U
#define TD_EBPF_SHM_SLOTS 16U
#define TD_EBPF_SHM_TEXT_MAX 4096U /* codepoints per request */
#define TD_EBPF_SHM_MAX_BACKSPACES 4096U
#define TD_EBPF_SHM_POLICY_KEYS_MAX 256U
#define TD_EBPF_SHM_POLICY_KEY_LEN 32U
#define TD_EBPF_SHM_KEYMAP_APPS_MAX 64U
#define TD_EBPF_SHM_KEYMAP_APP_LEN 64U
#define TD_EBPF_SHM_FOCUSED_APP_LEN 128U

/* Slot states.  The producer owns EMPTY/WRITING; the daemon owns
 * PENDING/CLAIMED; the producer recycles a terminal slot. */
#define TD_EBPF_SLOT_EMPTY 0U
#define TD_EBPF_SLOT_WRITING 1U
#define TD_EBPF_SLOT_PENDING 2U
#define TD_EBPF_SLOT_CLAIMED 3U
#define TD_EBPF_SLOT_DONE 4U
#define TD_EBPF_SLOT_CANCELLED 5U
#define TD_EBPF_SLOT_FAILED 6U

struct td_ebpf_shm_control {
    uint32_t magic;
    uint32_t version;
    uint32_t size; /* sizeof(struct td_ebpf_shm_region) */
    uint32_t ready;
    int32_t daemon_pid;
    uint32_t reserved0;
    uint64_t reserved1;
    uint32_t generation; /* local to one mapping */
    uint32_t wake;       /* futex word: bumped on publish and completion */
    int32_t addon_pid;   /* inherited socket peer */
    uint32_t log_level;  /* addon-owned: level + 1; zero means unset */
    uint64_t reserved3;
    uint64_t focus_generation; /* observer focus epoch, published by the daemon */
    uint32_t shutdown_requested;
    uint32_t active;     /* 1 when eBPF mode is active */
    uint32_t policy_seq; /* seqlock for the policy block */
    uint32_t reserved[7];
    uint32_t focused_app_seq; /* seqlock for the observed Wayland app_id */
    char focused_app[TD_EBPF_SHM_FOCUSED_APP_LEN];
};

struct td_ebpf_shm_policy {
    uint32_t reserved_preset;
    uint32_t reserved_key_count;
    uint32_t keymap_default; /* 0 = Extended, 1 = Auto */
    uint32_t keymap_app_count;
    uint32_t codec_default; /* td::Codec value */
    uint32_t reserved;
    char reserved_keys[TD_EBPF_SHM_POLICY_KEYS_MAX][TD_EBPF_SHM_POLICY_KEY_LEN];
    char keymap_apps[TD_EBPF_SHM_KEYMAP_APPS_MAX][TD_EBPF_SHM_KEYMAP_APP_LEN];
    uint8_t keymap_modes[TD_EBPF_SHM_KEYMAP_APPS_MAX];
    uint8_t codec_modes[TD_EBPF_SHM_KEYMAP_APPS_MAX];
};

/* Keymap selection for a Wayland eBPF request (stored in reserved[0]). */
#define TD_EBPF_KEYMAP_EXTENDED 0U
#define TD_EBPF_KEYMAP_AUTO 1U
#define TD_EBPF_KEYMAP_UNSET 0xFFU
#define TD_EBPF_CODEC_UNSET 0xFFU

struct td_ebpf_shm_request {
    uint64_t id;  /* request id, unique per addon */
    uint64_t seq; /* producer sequence, defines FIFO order */
    uint64_t focus_generation;
    uint32_t generation;
    uint32_t state; /* TD_EBPF_SLOT_* */
    uint32_t cancelled;
    uint32_t backspace_count;
    uint32_t text_len; /* codepoints */
    int32_t result;    /* daemon: 0 ok, -errno */
    uint32_t applied;  /* daemon: keys applied before the failure */
    uint32_t reserved[4];
    uint32_t text[TD_EBPF_SHM_TEXT_MAX];
};

struct td_ebpf_shm_region {
    struct td_ebpf_shm_control control;
    struct td_ebpf_shm_policy policy;
    struct td_ebpf_shm_request slots[TD_EBPF_SHM_SLOTS];
};
