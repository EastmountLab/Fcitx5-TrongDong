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
#include <unistd.h>

namespace {
    constexpr int kCapSysPtrace = 19;

    uint64_t capEff() {
        FILE* file = std::fopen("/proc/self/status", "r");
        if (file == nullptr)
            return 0;
        char     line[256];
        uint64_t value = 0;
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
    const bool privileged = (capEff() & (1ULL << kCapSysPtrace)) != 0U;
    // Never probe a real session from the test: with no display socket the
    // helper exits immediately even when the capability is present.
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
    if (!privileged) {
        assert(!started);
        assert(td::fdAcquireServerPid() == 0);
        assert(td::fdAcquireServerFamily() == 0);
    }
    // Stopping is always safe, whether or not the helper was started.
    td::fdAcquireStop();
    assert(td::fdAcquireServerPid() == 0);
    assert(td::fdAcquireServerFamily() == 0);
    td::fdAcquireStop();
    return 0;
}
