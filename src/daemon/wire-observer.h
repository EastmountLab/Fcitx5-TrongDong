/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Shared by the BPF object (C, clang -target bpf) and the userspace observer
 * (C++). It must stay plain C with a fixed layout, so the C++-only style checks
 * below do not apply: enum class, std::array and std::uint8_t are unavailable
 * to the BPF target, and the ring buffer record has to be a POD byte array.
 */
#pragma once
#include <linux/types.h>

/* NOLINTBEGIN(cppcoreguidelines-macro-to-enum,modernize-macro-to-enum,cppcoreguidelines-use-enum-class,performance-enum-size,modernize-avoid-c-arrays) */
#define TD_WIRE_CHUNK               4096
#define TD_WIRE_MAX_CHUNKS          32
#define TD_WIRE_RING_BYTES          (8U * 1024U * 1024U)
#define TD_WIRE_KEYBOARD_RING_BYTES (1U * 1024U * 1024U)

enum td_wire_kind {
    TD_WIRE_BYTES           = 1,
    TD_WIRE_KEYBOARD        = 2,
    TD_WIRE_LOST            = 3,
    TD_WIRE_KEYBOARD_OBJECT = 4,
    TD_WIRE_CLIENT_KEYBOARD = 5,
    TD_WIRE_CLIENT_BYTES    = 6,
    TD_WIRE_CLIENT_CONNECT  = 7,
};

struct td_wire_fd_key {
    __u32 tgid;
    __s32 fd;
};

struct td_wire_fd_value {
    __u64 inode;
};

struct td_wire_event {
    __u32         kind;
    __u32         tgid;
    __s32         fd;
    __u32         length;
    __u64         inode;
    __u64         timestamp_ns;
    __u32         object_id;
    __u32         opcode;
    __u32         serial;
    __u32         time_ms;
    __u32         keycode;
    __u32         state;
    __u32         format;
    __u32         keymap_size;
    __s32         keymap_fd;
    __u32         pad;
    __u64         connection_inode;
    __s32         client_pid;
    __u32         pad2;
    unsigned char data[TD_WIRE_CHUNK];
};
/* NOLINTEND(cppcoreguidelines-macro-to-enum,modernize-macro-to-enum,cppcoreguidelines-use-enum-class,performance-enum-size,modernize-avoid-c-arrays) */
