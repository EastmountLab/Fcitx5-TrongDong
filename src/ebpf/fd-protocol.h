/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Shared protocol constants for the eBPF daemon and its tests. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

/* NOLINTBEGIN(cppcoreguidelines-macro-to-enum,modernize-macro-to-enum,cppcoreguidelines-use-enum-class,performance-enum-size,modernize-avoid-c-arrays,cppcoreguidelines-pro-bounds-constant-array-index,modernize-avoid-c-style-cast,cppcoreguidelines-pro-bounds-pointer-arithmetic,modernize-use-int-suffix,modernize-use-auto,modernize-use-integer-sign-comparison)
 */

enum td_ebpf_fd_family {
    TD_EBPF_FAMILY_WAYLAND = 1,
    TD_EBPF_FAMILY_X11 = 2,
};

#define TD_EBPF_KEYMAP_VARIANT_EXTENDED 0U
#define TD_EBPF_KEYMAP_VARIANT_ANSI24 1U
#define TD_EBPF_KEYMAP_VARIANT_DEAD8 2U
#define TD_EBPF_KEYMAP_VARIANT_COMPACT 3U
#define TD_EBPF_KEYMAP_VARIANT_COUNT 4U

#define TD_EBPF_KEYMAP_CACHE_MAX_CONNECTIONS 64U

/* Session-scoped keymap cache path (kept for the session-name test). */
static inline int td_ebpf_keymap_cache_path(char* buffer, size_t size) {
    if (size == 0)
        return 0;
    buffer[0] = '\0';

    const char*        override = getenv("TRONGDONG_EBPF_KEYMAP_CACHE");
    const char*        session = getenv("XDG_SESSION_ID");
    const unsigned int uid = (unsigned int)getuid();
    int                n;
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
    const char* session = getenv("XDG_SESSION_ID");
    int         n;
    if (override != NULL && override[0] != '\0')
        n = snprintf(buffer, size, "%s", override);
    else if (session != NULL && session[0] != '\0')
        n = snprintf(buffer, size, "trongdongd-%u-%s", (unsigned int)getuid(), session);
    else
        n = snprintf(buffer, size, "trongdongd-%u", (unsigned int)getuid());
    if (n <= 0 || (size_t)n >= size) {
        buffer[0] = '\0';
        return 0;
    }
    return n;
}

/* The abstract address can distinguish sessions. Its name is not authentication. */
static inline socklen_t td_ebpf_fd_address_named(struct sockaddr_un* address, const char* name,
                                                 size_t length) {
    memset(address, 0, sizeof(*address));
    address->sun_family = AF_UNIX;
    if (length == 0 || length >= 64U || length >= sizeof(address->sun_path) ||
        memchr(name, '\0', length) != NULL)
        return 0;
    memcpy(address->sun_path + 1, name, length);
    return (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + length);
}

static inline socklen_t td_ebpf_fd_address(struct sockaddr_un* address) {
    char      name[64];
    const int n = td_ebpf_fd_socket_name(name, sizeof(name));
    return td_ebpf_fd_address_named(address, name, (size_t)n);
}

/* NOLINTEND(cppcoreguidelines-macro-to-enum,modernize-macro-to-enum,cppcoreguidelines-use-enum-class,performance-enum-size,modernize-avoid-c-arrays,cppcoreguidelines-pro-bounds-constant-array-index,modernize-avoid-c-style-cast,cppcoreguidelines-pro-bounds-pointer-arithmetic,modernize-use-int-suffix,modernize-use-auto,modernize-use-integer-sign-comparison)
 */
