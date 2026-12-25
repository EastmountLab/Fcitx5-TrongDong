/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Shared between the preloaded shim (C) and the fcitx5 addon (C++). */
#pragma once
#include <stddef.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

/* Shared with the preloaded shim, which is plain C. */
/* NOLINTBEGIN(cppcoreguidelines-macro-to-enum,modernize-macro-to-enum,cppcoreguidelines-use-enum-class,performance-enum-size,modernize-avoid-c-arrays,cppcoreguidelines-pro-bounds-constant-array-index,modernize-avoid-c-style-cast,cppcoreguidelines-pro-bounds-pointer-arithmetic,modernize-use-int-suffix,modernize-use-auto,modernize-use-integer-sign-comparison) */

#define TD_EBPF_FD_VERSION       4U
#define TD_EBPF_FD_SOCKET_PREFIX "trongdongd-"
/* TRACK/WAYLAND/X11 messages may set this bit in `reserved` to ask the daemon
 * for a synchronous ACK after the socket has been registered in the BPF maps.
 * The shim waits for the ACK in connect() so a fast client cannot send
 * wl_seat.get_keyboard before the kernel capture is armed. */
#define TD_EBPF_FD_ACK_FLAG      0x80000000U

enum td_ebpf_fd_family {
    TD_EBPF_FAMILY_WAYLAND = 1,
    TD_EBPF_FAMILY_X11     = 2,
    TD_EBPF_FAMILY_KEYMAP  = 3,
    TD_EBPF_FAMILY_ACK     = 0xFD,
    TD_EBPF_FAMILY_TRACK   = 0xFE,
};

/* One message per send; the fd, when present, travels as SCM_RIGHTS. */
struct td_ebpf_fd_message {
    uint32_t version;
    uint32_t family;
    int32_t  pid;
    uint32_t reserved;          /* KEYMAP: hash of the stock keymap text */
    uint32_t policy_generation; /* KEYMAP: daemon rebind-policy generation */
    uint32_t reserved2;
    uint64_t inode;            /* socket inode the fd belongs to */
    uint32_t base;             /* KEYMAP: first keycode of the added Unicode table */
    uint32_t count;            /* KEYMAP: number of keycodes added */
    uint32_t keymap_object_id; /* KEYMAP reply: wl_keyboard object id */
    uint32_t keymap_format;    /* KEYMAP reply: keymap event format (0 if unknown) */
    uint32_t keymap_size;      /* KEYMAP reply: keymap event size (0 if unknown) */
    uint32_t keymap_object_count; /* KEYMAP reply: number of wl_keyboard object ids */
    uint32_t keymap_object_ids[8]; /* KEYMAP reply: all wl_keyboard object ids */
};


#define TD_EBPF_KEYMAP_VARIANT_HYBRID   0U
#define TD_EBPF_KEYMAP_VARIANT_REBIND   1U
#define TD_EBPF_KEYMAP_VARIANT_EXTENDED 2U
#define TD_EBPF_KEYMAP_VARIANT_COMPOSE  3U

#define TD_EBPF_APP_CONFIG_MAGIC   0x54444143U /* "TDAC" */
#define TD_EBPF_APP_CONFIG_VERSION 1U
#define TD_EBPF_APP_CONFIG_MAX     64U
#define TD_EBPF_APP_CONFIG_APP_LEN 128U

struct td_ebpf_app_config_entry {
    uint64_t client_inode;
    int32_t  client_pid;
    uint32_t keymap_mode;    /* 0 = extended, 1 = rebind, 2 = compose */
    uint32_t keymap_layout;  /* 0 = separate, 1 = hybrid */
    uint32_t keymap_variant; /* 0 = hybrid, 1 = rebind, 2 = extended, 3 = compose */
    char     app_id[TD_EBPF_APP_CONFIG_APP_LEN];
};

struct td_ebpf_app_config_header {
    uint32_t magic;
    uint32_t version;
    uint32_t size;
    uint32_t count;
    uint32_t generation;
    uint32_t reserved;
    uint64_t session_id;
    uint64_t daemon_start_time;
    int32_t  daemon_pid;
    uint32_t reserved2;
};

static inline int td_ebpf_app_config_path(char* buffer, size_t size) {
    if (size == 0)
        return 0;
    buffer[0] = '\0';
    const char* override = getenv("TRONGDONG_EBPF_APP_CONFIG");
    const char* session  = getenv("XDG_SESSION_ID");
    const unsigned int uid = (unsigned int)getuid();
    int n;
    if (override != NULL && override[0] != '\0')
        n = snprintf(buffer, size, "%s", override);
    else if (session != NULL && session[0] != '\0') {
        if (strchr(session, '/') != NULL)
            return 0;
        n = snprintf(buffer, size, "/dev/shm/trongdongd-apps-%u-%s", uid, session);
    } else {
        n = snprintf(buffer, size, "/dev/shm/trongdongd-apps-%u", uid);
    }
    if (n <= 0 || (size_t)n >= size) {
        buffer[0] = '\0';
        return 0;
    }
    return n;
}

#define TD_EBPF_KEYMAP_CACHE_MAGIC           0x54444B43U /* "TDKC" */
#define TD_EBPF_KEYMAP_CACHE_VERSION         7U
#define TD_EBPF_KEYMAP_CACHE_MAX_CONNECTIONS 64U

/* Prebuilt extended keymap shared by the daemon as a fallback when the
 * socket memfd reply cannot arrive before the keymap event (for example a
 * nonblocking Wayland receive).  The shim validates the stock hash, size,
 * daemon identity and extended keymap magic before using it; any mismatch
 * fails open. */
struct td_ebpf_keymap_cache_entry {
    uint64_t client_inode;
    uint64_t client_start_time;
    int32_t  client_pid;
    uint32_t object_id;
    uint32_t format;
    uint32_t size;
    uint32_t keymap_mode;
    uint32_t keymap_variant;
};

struct td_ebpf_keymap_cache_header {
    uint32_t magic;
    uint32_t version;
    uint32_t stock_hash;
    uint32_t stock_size;
    uint32_t extended_size;
    uint32_t policy_generation;
    uint32_t base;
    uint32_t count;
    int32_t  daemon_pid;
    uint32_t extended_hash;
    uint32_t rebind_size;
    uint32_t rebind_hash;
    uint32_t rebind_base;
    uint32_t rebind_count;
    uint32_t compose_size;
    uint32_t compose_hash;
    uint32_t compose_base;
    uint32_t compose_count;
    uint32_t hybrid_size;
    uint32_t hybrid_hash;
    uint32_t hybrid_base;
    uint32_t hybrid_count;
    uint64_t daemon_start_time;
    uint64_t session_id;
    uint32_t connection_count;
    uint32_t generation;
};

static inline uint64_t td_ebpf_session_id(void) {
    uint64_t    hash   = 1469598103934665603ULL;
    const char* keys[] = {"XDG_SESSION_ID", "WAYLAND_DISPLAY", "DISPLAY", "XDG_RUNTIME_DIR"};
    for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); ++k) {
        const char* value = getenv(keys[k]);
        if (value == NULL)
            value = "";
        for (const unsigned char* p = (const unsigned char*)value; *p != 0; ++p) {
            hash ^= *p;
            hash *= 1099511628211ULL;
        }
        hash ^= 0xFFU;
        hash *= 1099511628211ULL;
    }
    hash ^= (uint64_t)getuid();
    hash *= 1099511628211ULL;
    return hash;
}

static inline int td_ebpf_keymap_cache_path(char* buffer, size_t size) {
    if (size == 0)
        return 0;
    buffer[0] = '\0';

    const char* override = getenv("TRONGDONG_EBPF_KEYMAP_CACHE");
    const char* session = getenv("XDG_SESSION_ID");
    const unsigned int uid = (unsigned int)getuid();
    int n;
    if (override != NULL && override[0] != '\0') {
        n = snprintf(buffer, size, "%s", override);
    } else if (session != NULL && session[0] != '\0') {
        if (strchr(session, '/') != NULL)
            return 0;
        n = snprintf(buffer, size, "/dev/shm/trongdongd-keymap-%u-%s", uid, session);
    } else {
        n = snprintf(buffer, size, "/dev/shm/trongdongd-keymap-%u", uid);
    }
    if (n <= 0 || (size_t)n >= size) {
        buffer[0] = '\0';
        return 0;
    }
    return n;
}

/* Default abstract name: "trongdongd-<uid>[-<XDG_SESSION_ID>]". */
static inline int td_ebpf_fd_socket_name(char* buffer, size_t size) {
    if (size == 0)
        return 0;
    buffer[0] = '\0';

    const char* override = getenv("TRONGDONG_EBPF_SOCKET_NAME");
    const char* session  = getenv("XDG_SESSION_ID");
    int n;
    if (override != NULL && override[0] != '\0')
        n = snprintf(buffer, size, "%s", override);
    else if (session != NULL && session[0] != '\0')
        n = snprintf(buffer, size, "%s%u-%s", TD_EBPF_FD_SOCKET_PREFIX, (unsigned int)getuid(), session);
    else
        n = snprintf(buffer, size, "%s%u", TD_EBPF_FD_SOCKET_PREFIX, (unsigned int)getuid());
    if (n <= 0 || (size_t)n >= size) {
        buffer[0] = '\0';
        return 0;
    }
    return n;
}

/* The abstract address can distinguish sessions. Its name is not authentication. */
static inline socklen_t td_ebpf_fd_address_named(struct sockaddr_un* address,
                                                const char* name, size_t length) {
    memset(address, 0, sizeof(*address));
    address->sun_family = AF_UNIX;
    if (length == 0 || length >= 64U || length >= sizeof(address->sun_path) ||
        memchr(name, '\0', length) != NULL)
        return 0;
    memcpy(address->sun_path + 1, name, length);
    return (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + length);
}

static inline socklen_t td_ebpf_fd_address(struct sockaddr_un* address) {
    char name[64];
    const int n = td_ebpf_fd_socket_name(name, sizeof(name));
    return td_ebpf_fd_address_named(address, name, (size_t)n);
}

/* NOLINTEND(cppcoreguidelines-macro-to-enum,modernize-macro-to-enum,cppcoreguidelines-use-enum-class,performance-enum-size,modernize-avoid-c-arrays,cppcoreguidelines-pro-bounds-constant-array-index,modernize-avoid-c-style-cast,cppcoreguidelines-pro-bounds-pointer-arithmetic,modernize-use-int-suffix,modernize-use-auto,modernize-use-integer-sign-comparison) */
