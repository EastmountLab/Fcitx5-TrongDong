/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "activation.h"

#include <link.h>
#include <linux/capability.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/syscall.h>
#include <unistd.h>

static _Atomic int shim_active_cached = -1;

static int has_trongdong_object(struct dl_phdr_info* info, size_t size, void* data) {
    (void)size;
    (void)data;
    return info->dlpi_name != NULL && strstr(info->dlpi_name, "libtrongdong.so") != NULL;
}

static int has_privileged_caps(void) {
    if (getuid() == 0)
        return 0; /* a root desktop session is allowed unless AT_SECURE */
    struct __user_cap_header_struct header = {_LINUX_CAPABILITY_VERSION_3, 0};
    struct __user_cap_data_struct   data[2];
    memset(data, 0, sizeof(data));
    if (syscall(SYS_capget, &header, data) != 0)
        return 0;
    const unsigned int low  = (1U << 21) | (1U << 19); /* CAP_SYS_ADMIN, CAP_SYS_PTRACE */
    const unsigned int high = (1U << 7) | (1U << 6);   /* CAP_PERFMON, CAP_BPF */
    return (data[0].effective & low) != 0 || (data[1].effective & high) != 0;
}

void td_shim_compute_active(void) {
    int value = 0;
    if (getauxval(AT_SECURE) == 0 && getuid() == geteuid() && getgid() == getegid() && !has_privileged_caps()) {
        const char* wayland     = getenv("WAYLAND_DISPLAY");
        const char* wsocket     = getenv("WAYLAND_SOCKET");
        const char* display     = getenv("DISPLAY");
        const int   has_display = (wayland != NULL && wayland[0] != 0) || (wsocket != NULL && wsocket[0] != 0) || (display != NULL && display[0] != 0);
        if (has_display) {
            char          exe[4096];
            const ssize_t n    = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
            int           host = 0;
            if (n > 0) {
                exe[n]           = 0;
                const char* base = strrchr(exe, '/');
                base             = base != NULL ? base + 1 : exe;
                host             = strcmp(base, "fcitx5") == 0 || strcmp(base, "Xwayland") == 0 || strcmp(base, "XWayland") == 0 || strcmp(base, "trongdongd") == 0 ||
                    strcmp(base, "fcitx5-trongdong-server") == 0;
            }
            if (!host && dl_iterate_phdr(has_trongdong_object, NULL) != 0)
                host = 1;
            value = host ? 0 : 1;
        }
    }
    atomic_store_explicit(&shim_active_cached, value, memory_order_release);
}

int td_shim_active(void) {
    int value = atomic_load_explicit(&shim_active_cached, memory_order_acquire);
    return value > 0 ? 1 : 0;
}
