/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Guard test for the privileged fd acquirer: without CAP_SYS_PTRACE the
 * daemon must stay on the unprivileged path and never fork a helper. */
#include "fd-acquire.hpp"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <unistd.h>

namespace {
    constexpr int kCapSysPtrace = 19;

    std::optional<uint64_t> capEff() {
        FILE* file = std::fopen("/proc/self/status", "r");
        if (file == nullptr)
            return std::nullopt;
        char line[256];
        std::optional<uint64_t> value;
        while (std::fgets(line, sizeof(line), file) != nullptr) {
            if (std::strncmp(line, "CapEff:\t", 8) == 0) {
                value = std::strtoull(line + 8, nullptr, 16);
                break;
            }
        }
        std::fclose(file);
        return value;
    }
} // namespace

int main() {
    const auto effective = capEff();
    if (!effective || (*effective & (1ULL << kCapSysPtrace)) != 0U) {
        std::fputs("SKIP: fd acquirer guard needs readable CapEff without CAP_SYS_PTRACE\n", stderr);
        return 77;
    }
    // Never probe a real session from the test.
    (void)unsetenv("WAYLAND_DISPLAY");
    (void)unsetenv("DISPLAY");
    int callbacks = 0;
    const bool prepared = td::fdAcquirePrepare();
    assert(td::fdAcquireServerPid() == 0);
    const bool started = prepared && td::fdAcquireStart([&](td::AcquiredClient&& client) {
        ++callbacks;
        if (client.fd >= 0)
            close(client.fd);
        if (client.acceptedFd >= 0)
            close(client.acceptedFd);
    });
    assert(!started);
    assert(callbacks == 0);
    assert(td::fdAcquireServerPid() == 0);
    assert(td::fdAcquireServerFamily() == 0);
    // Stopping is always safe, whether or not the helper was started.
    td::fdAcquireStop();
    assert(td::fdAcquireServerPid() == 0);
    assert(td::fdAcquireServerFamily() == 0);
    td::fdAcquireStop();
    return 0;
}
