/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include "fd-guard.hpp"
#include <fcntl.h>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace td::ipc {

inline bool trustedFcitxLauncher(pid_t pid, std::string_view path) {
    if (pid <= 1 || !path.starts_with('/') || path.size() <= 1)
        return false;
    // Walk the fixed, install-time path from /, without following symlinks
    // or trusting anything a non-root user can replace.
    FdGuard dir(open("/", O_PATH | O_DIRECTORY | O_CLOEXEC));
    path.remove_prefix(1);
    struct stat expected{};
    for (;;) {
        const auto slash = path.find('/');
        const auto part = path.substr(0, slash);
        if (part.empty() || part == "." || part == ".." || !dir.isValid())
            return false;
        const bool last = slash == path.npos;
        FdGuard next(openat(dir.get(), std::string(part).c_str(),
                            O_PATH | O_CLOEXEC | O_NOFOLLOW | (last ? 0 : O_DIRECTORY)));
        if (!next.isValid() || fstat(next.get(), &expected) != 0 || expected.st_uid != 0 ||
            (expected.st_mode & (S_IWGRP | S_IWOTH)) ||
            (last ? !S_ISREG(expected.st_mode) : !S_ISDIR(expected.st_mode)))
            return false;
        dir = std::move(next);
        if (last)
            break;
        path.remove_prefix(slash + 1);
    }
    const std::string proc = "/proc/" + std::to_string(pid) + "/exe";
    FdGuard actual(open(proc.c_str(), O_PATH | O_CLOEXEC));
    struct stat executable{};
    return actual.isValid() && fstat(actual.get(), &executable) == 0 &&
           expected.st_dev == executable.st_dev && expected.st_ino == executable.st_ino;
}

} // namespace td::ipc
