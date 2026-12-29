/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include <cerrno>
#include <cstdint>
#include <linux/capability.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace td {

inline bool limitSetupCapabilities(uint64_t mask) {
    __user_cap_header_struct header{.version = _LINUX_CAPABILITY_VERSION_3, .pid = 0};
    __user_cap_data_struct allowed[2]{};
    if (prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_CLEAR_ALL, 0L, 0L, 0L) != 0 ||
        syscall(SYS_capget, &header, allowed) != 0)
        return false;

    for (unsigned i = 0; i < 2; ++i) {
        const auto bits = static_cast<uint32_t>(mask >> (i * 32));
        allowed[i].effective &= bits;
        allowed[i].permitted &= bits;
        allowed[i].inheritable = 0U;
    }
    __user_cap_data_struct actual[2]{};
    if (syscall(SYS_capset, &header, allowed) != 0 ||
        syscall(SYS_capget, &header, actual) != 0)
        return false;
    for (unsigned i = 0; i < 2; ++i) {
        if (actual[i].effective != allowed[i].effective ||
            actual[i].permitted != allowed[i].permitted || actual[i].inheritable != 0U) {
            errno = EPERM;
            return false;
        }
    }
    return true;
}

inline bool limitSetupCapabilities() {
    return limitSetupCapabilities((uint64_t{1} << CAP_BPF) | (uint64_t{1} << CAP_PERFMON) |
                                  (uint64_t{1} << CAP_NET_ADMIN));
}

inline bool dropRuntimePrivileges() {
    if (prctl(PR_SET_NO_NEW_PRIVS, 1L, 0L, 0L, 0L) != 0 ||
        prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_CLEAR_ALL, 0L, 0L, 0L) != 0)
        return false;

    __user_cap_header_struct header{.version = _LINUX_CAPABILITY_VERSION_3, .pid = 0};
    __user_cap_data_struct data[2]{};
    if (syscall(SYS_capset, &header, data) != 0 || syscall(SYS_capget, &header, data) != 0)
        return false;

    for (const auto& caps : data) {
        if (caps.effective != 0U || caps.permitted != 0U || caps.inheritable != 0U) {
            errno = EPERM;
            return false;
        }
    }
    const int locked = prctl(PR_GET_NO_NEW_PRIVS, 0L, 0L, 0L, 0L);
    if (locked == 0)
        errno = EPERM;
    return locked == 1;
}

} // namespace td
