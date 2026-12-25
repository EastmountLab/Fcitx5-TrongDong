/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "keymap-cache.h"
#include "ebpf/fd-protocol.h"

#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

uint32_t td_shim_keymap_hash(const char* data, size_t len) {
    uint32_t hash = 2166136261U;
    for (size_t i = 0; i < len; ++i) {
        hash ^= (unsigned char)data[i];
        hash *= 16777619U;
    }
    return hash;
}

static int read_proc_start_time(pid_t pid, uint64_t* start_time) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    char          buffer[4096];
    const ssize_t n = read(fd, buffer, sizeof(buffer) - 1);
    close(fd);
    if (n <= 0)
        return 0;
    buffer[n]         = 0;
    char* close_paren = strrchr(buffer, ')');
    if (close_paren == NULL)
        return 0;
    char* p = close_paren + 2;
    for (int i = 0; i < 19; ++i) {
        while (*p != 0 && *p != ' ')
            ++p;
        while (*p == ' ')
            ++p;
        if (*p == 0)
            return 0;
    }
    char* end                      = NULL;
    errno                          = 0;
    const unsigned long long value = strtoull(p, &end, 10);
    if (errno != 0 || end == p)
        return 0;
    *start_time = (uint64_t)value;
    return 1;
}

int td_shim_read_keymap_cache(int* out_fd, uint32_t* base, uint32_t* count, uint32_t* policy_generation, uint32_t* keymap_mode, uint32_t* object_ids, size_t max_ids,
                             size_t* object_count, uint32_t stock_hash, uint32_t stock_size, uint64_t client_inode, int preferred_mode) {
    char path[128];
    if (td_ebpf_keymap_cache_path(path, sizeof(path)) <= 0)
        return 0;
    const int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0)
        return 0;
    struct stat  status;
    const off_t  entries_size  = (off_t)(TD_EBPF_KEYMAP_CACHE_MAX_CONNECTIONS * sizeof(struct td_ebpf_keymap_cache_entry));
    const size_t metadata_size = sizeof(struct td_ebpf_keymap_cache_header) + (size_t)entries_size;
    if (fstat(fd, &status) != 0 || !S_ISREG(status.st_mode) || status.st_uid != getuid() || (status.st_mode & 0077) != 0 || status.st_size != (off_t)metadata_size) {
        close(fd);
        return 0;
    }
    void* map = mmap(NULL, metadata_size, PROT_READ, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) {
        close(fd);
        return 0;
    }
    const struct td_ebpf_keymap_cache_header* mapped = (const struct td_ebpf_keymap_cache_header*)map;
    struct td_ebpf_keymap_cache_header        header;
    struct td_ebpf_keymap_cache_entry         entries[TD_EBPF_KEYMAP_CACHE_MAX_CONNECTIONS];
    int                                          consistent = 0;
    for (int attempt = 0; attempt < 32; ++attempt) {
        const uint32_t gen1 = __atomic_load_n(&mapped->generation, __ATOMIC_ACQUIRE);
        if (gen1 == 0U || (gen1 & 1U) != 0U) {
            sched_yield();
            continue;
        }
        header = *mapped;
        memcpy(entries, mapped + 1, sizeof(entries));
        const uint32_t gen2 = __atomic_load_n(&mapped->generation, __ATOMIC_ACQUIRE);
        if (gen1 == gen2) {
            consistent = 1;
            break;
        }
        sched_yield();
    }
    munmap(map, metadata_size);
    close(fd);
    if (!consistent) {
        return 0;
    }
    if (header.magic != TD_EBPF_KEYMAP_CACHE_MAGIC || header.version != TD_EBPF_KEYMAP_CACHE_VERSION || header.stock_hash != stock_hash || header.stock_size != stock_size ||
        header.policy_generation == 0U || header.daemon_pid <= 0 || header.session_id != td_ebpf_session_id() ||
        header.connection_count > TD_EBPF_KEYMAP_CACHE_MAX_CONNECTIONS)
        return 0;
    uint64_t self_start = 0;
    if (!read_proc_start_time(getpid(), &self_start))
        return 0;
    int      selected_mode = preferred_mode >= 0 && preferred_mode <= 3 ? preferred_mode : -1;
    size_t   found = 0;
    for (uint32_t i = 0; i < header.connection_count; ++i) {
        if (entries[i].object_id == 0U || entries[i].client_start_time != self_start)
            continue;
        if (entries[i].client_pid != getpid() && (entries[i].client_inode == 0U || entries[i].client_inode != client_inode))
            continue;
        if (entries[i].client_inode != 0U && entries[i].client_inode != client_inode)
            continue;
        if (entries[i].format != 0U && entries[i].format != 1U)
            continue;
        if (entries[i].keymap_variant > 3U)
            continue;
        if (selected_mode < 0)
            selected_mode = (int)entries[i].keymap_variant;
        if (preferred_mode < 0 && (int)entries[i].keymap_variant != selected_mode)
            continue;
        int duplicate = 0;
        for (size_t j = 0; j < found; ++j)
            if (object_ids[j] == entries[i].object_id)
                duplicate = 1;
        if (!duplicate && found < max_ids)
            object_ids[found++] = entries[i].object_id;
    }
    if (selected_mode < 0 || found == 0)
        return 0;
    uint64_t daemon_start = 0;
    if (!read_proc_start_time((pid_t)header.daemon_pid, &daemon_start) || daemon_start != header.daemon_start_time) {
        return 0;
    }
    uint32_t    size = 0, hash = 0, selected_base = 0, selected_count = 0;
    const char* suffix = ".hybrid.xkb";
    if (selected_mode == 0) {
        size = header.hybrid_size;
        hash = header.hybrid_hash;
        selected_base = header.hybrid_base;
        selected_count = header.hybrid_count;
    } else if (selected_mode == 1) {
        size = header.rebind_size;
        hash = header.rebind_hash;
        selected_base = header.rebind_base;
        selected_count = header.rebind_count;
        suffix = ".rebind.xkb";
    } else if (selected_mode == 2) {
        size = header.extended_size;
        hash = header.extended_hash;
        selected_base = header.base;
        selected_count = header.count;
        suffix = ".extended.xkb";
    } else {
        size = header.compose_size;
        hash = header.compose_hash;
        selected_base = header.compose_base;
        selected_count = header.compose_count;
        suffix = ".compose.xkb";
    }
    if (size == 0U || size > TD_KEYMAP_LIMIT || selected_count == 0U)
        return 0;
    char extPath[192];
    if (snprintf(extPath, sizeof(extPath), "%s%s", path, suffix) <= 0 || (size_t)snprintf(extPath, sizeof(extPath), "%s%s", path, suffix) >= sizeof(extPath))
        return 0;
    const int extFd = open(extPath, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (extFd < 0)
        return 0;
    struct stat extStatus;
    if (fstat(extFd, &extStatus) != 0 || !S_ISREG(extStatus.st_mode) || extStatus.st_uid != getuid() || (extStatus.st_mode & 0077) != 0 ||
        extStatus.st_size < 10 || extStatus.st_size != (off_t)size) {
        close(extFd);
        return 0;
    }
    char* text = (char*)malloc(size);
    if (text == NULL) {
        close(extFd);
        return 0;
    }
    if (pread(extFd, text, size, 0) != (ssize_t)size || memcmp(text, "xkb_keymap", 10) != 0 ||
        td_shim_keymap_hash(text, size) != hash) {
        free(text);
        close(extFd);
        return 0;
    }
    close(extFd);
    const int memory = (int)syscall(SYS_memfd_create, "trongdong-keymap", MFD_CLOEXEC);
    if (memory < 0 || ftruncate(memory, (off_t)size) != 0 || pwrite(memory, text, size, 0) != (ssize_t)size) {
        if (memory >= 0)
            close(memory);
        free(text);
        return 0;
    }
    free(text);
    *out_fd            = memory;
    *base              = selected_base;
    *count             = selected_count;
    *policy_generation = header.policy_generation;
    *keymap_mode       = (uint32_t)selected_mode;
    *object_count      = found;
    return 1;
}

int td_shim_read_app_config(uint64_t client_inode, uint32_t* keymap_mode, uint32_t* keymap_layout, uint32_t* keymap_variant) {
    char path[128];
    if (td_ebpf_app_config_path(path, sizeof(path)) <= 0)
        return 0;
    const int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0)
        return 0;
    const size_t metadata_size = sizeof(struct td_ebpf_app_config_header) + sizeof(struct td_ebpf_app_config_entry) * TD_EBPF_APP_CONFIG_MAX;
    struct stat status;
    if (fstat(fd, &status) != 0 || !S_ISREG(status.st_mode) || status.st_uid != getuid() || (status.st_mode & 0077) != 0 || status.st_size != (off_t)metadata_size) {
        close(fd);
        return 0;
    }
    void* map = mmap(NULL, metadata_size, PROT_READ, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) {
        close(fd);
        return 0;
    }
    const struct td_ebpf_app_config_header* mapped = (const struct td_ebpf_app_config_header*)map;
    struct td_ebpf_app_config_header header;
    struct td_ebpf_app_config_entry entries[TD_EBPF_APP_CONFIG_MAX];
    int consistent = 0;
    for (int attempt = 0; attempt < 32; ++attempt) {
        const uint32_t gen1 = __atomic_load_n(&mapped->generation, __ATOMIC_ACQUIRE);
        if (gen1 == 0U || (gen1 & 1U) != 0U) {
            sched_yield();
            continue;
        }
        header = *mapped;
        memcpy(entries, mapped + 1, sizeof(entries));
        const uint32_t gen2 = __atomic_load_n(&mapped->generation, __ATOMIC_ACQUIRE);
        if (gen1 == gen2) {
            consistent = 1;
            break;
        }
        sched_yield();
    }
    munmap(map, metadata_size);
    close(fd);
    if (!consistent || header.magic != TD_EBPF_APP_CONFIG_MAGIC || header.version != TD_EBPF_APP_CONFIG_VERSION ||
        header.size != (uint32_t)metadata_size || header.count > TD_EBPF_APP_CONFIG_MAX || header.daemon_pid <= 0 ||
        header.session_id != td_ebpf_session_id())
        return 0;
    uint64_t daemon_start = 0;
    if (!read_proc_start_time((pid_t)header.daemon_pid, &daemon_start) || daemon_start != header.daemon_start_time)
        return 0;
    const pid_t self = getpid();
    int found = 0;
    int found_named = 0;
    for (uint32_t i = 0; i < header.count; ++i) {
        const int inode_match = client_inode != 0U && entries[i].client_inode == client_inode;
        const int pid_match = entries[i].client_pid == self;
        if (!inode_match && !pid_match)
            continue;
        const int named = entries[i].app_id[0] != '\0';
        if (!found || (inode_match && !found_named) || (named && !found_named)) {
            *keymap_mode = entries[i].keymap_mode;
            *keymap_layout = entries[i].keymap_layout;
            *keymap_variant = entries[i].keymap_variant;
            found = 1;
            found_named = named;
            if (inode_match && named)
                break;
        }
    }
    return found;
}
