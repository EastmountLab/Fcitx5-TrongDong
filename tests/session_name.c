/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "ebpf/fd-protocol.h"
#include <assert.h>

static void test_cache_path(void) {
    char actual[128], expected[128], small[12];
    const unsigned int uid = (unsigned int)getuid();
    assert(unsetenv("TRONGDONG_EBPF_KEYMAP_CACHE") == 0);
    assert(unsetenv("XDG_SESSION_ID") == 0);
    assert(snprintf(expected, sizeof(expected), "/dev/shm/trongdongd-keymap-%u", uid) > 0);
    assert(td_ebpf_keymap_cache_path(actual, sizeof(actual)) > 0);
    assert(strcmp(actual, expected) == 0);
    assert(setenv("XDG_SESSION_ID", "", 1) == 0);
    assert(td_ebpf_keymap_cache_path(actual, sizeof(actual)) > 0);
    assert(strcmp(actual, expected) == 0);

    assert(setenv("XDG_SESSION_ID", "c2", 1) == 0);
    assert(snprintf(expected, sizeof(expected), "/dev/shm/trongdongd-keymap-%u-c2", uid) > 0);
    assert(td_ebpf_keymap_cache_path(actual, sizeof(actual)) > 0);
    assert(strcmp(actual, expected) == 0);
    assert(setenv("XDG_SESSION_ID", "3", 1) == 0);
    assert(snprintf(expected, sizeof(expected), "/dev/shm/trongdongd-keymap-%u-3", uid) > 0);
    assert(td_ebpf_keymap_cache_path(actual, sizeof(actual)) > 0);
    assert(strcmp(actual, expected) == 0);
    assert(td_ebpf_keymap_cache_path(small, sizeof(small)) == 0 && small[0] == '\0');

    assert(setenv("XDG_SESSION_ID", "bad/session", 1) == 0);
    assert(td_ebpf_keymap_cache_path(actual, sizeof(actual)) == 0 && actual[0] == '\0');
    assert(setenv("TRONGDONG_EBPF_KEYMAP_CACHE", "/tmp/td-cache-test", 1) == 0);
    assert(td_ebpf_keymap_cache_path(actual, sizeof(actual)) > 0);
    assert(strcmp(actual, "/tmp/td-cache-test") == 0);
    assert(td_ebpf_keymap_cache_path(small, sizeof(small)) == 0 && small[0] == '\0');
}

int main(void) {
    struct sockaddr_un address;
    char first[64], second[64], expected[64], tiny[5];
    const unsigned int uid = (unsigned int)getuid();
    assert(snprintf(expected, sizeof(expected), "trongdongd-%u", uid) > 0);
    assert(unsetenv("TRONGDONG_EBPF_SOCKET_NAME") == 0);
    assert(unsetenv("XDG_SESSION_ID") == 0);
    assert(td_ebpf_fd_address(&address) > 0);
    assert(strcmp(address.sun_path + 1, expected) == 0);
    assert(setenv("XDG_SESSION_ID", "", 1) == 0);
    assert(td_ebpf_fd_address(&address) > 0);
    assert(strcmp(address.sun_path + 1, expected) == 0);

    assert(setenv("XDG_SESSION_ID", "c2", 1) == 0);
    assert(td_ebpf_fd_socket_name(first, sizeof(first)) > 0);
    assert(snprintf(expected, sizeof(expected), "trongdongd-%u-c2", uid) > 0);
    assert(strcmp(first, expected) == 0);
    assert(td_ebpf_fd_address(&address) ==
           offsetof(struct sockaddr_un, sun_path) + 1 + strlen(first));
    assert(address.sun_path[0] == '\0');
    assert(strcmp(address.sun_path + 1, first) == 0);

    assert(setenv("XDG_SESSION_ID", "3", 1) == 0);
    assert(td_ebpf_fd_socket_name(second, sizeof(second)) > 0);
    assert(snprintf(expected, sizeof(expected), "trongdongd-%u-3", uid) > 0);
    assert(strcmp(second, expected) == 0);
    assert(strcmp(first, second) != 0);
    assert(td_ebpf_fd_socket_name(tiny, sizeof(tiny)) == 0 && tiny[0] == '\0');

    assert(setenv("TRONGDONG_EBPF_SOCKET_NAME", "test-private-name", 1) == 0);
    assert(td_ebpf_fd_socket_name(second, sizeof(second)) > 0);
    assert(strcmp(second, "test-private-name") == 0);
    assert(td_ebpf_fd_socket_name(tiny, sizeof(tiny)) == 0 && tiny[0] == '\0');
    char limit[65];
    memset(limit, 'a', sizeof(limit) - 1);
    limit[63] = '\0';
    assert(setenv("TRONGDONG_EBPF_SOCKET_NAME", limit, 1) == 0);
    const socklen_t env_length = td_ebpf_fd_address(&address);
    assert(env_length == offsetof(struct sockaddr_un, sun_path) + 1 + 63);
    assert(td_ebpf_fd_address_named(&address, limit, 63) == env_length);
    limit[63] = 'a';
    limit[64] = '\0';
    assert(setenv("TRONGDONG_EBPF_SOCKET_NAME", limit, 1) == 0);
    assert(td_ebpf_fd_address(&address) == 0);
    assert(td_ebpf_fd_address_named(&address, limit, 64) == 0);
    test_cache_path();
    return 0;
}
