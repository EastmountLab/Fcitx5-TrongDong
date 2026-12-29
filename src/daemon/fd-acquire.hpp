/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Privileged fd acquisition without an LD_PRELOAD shim.
 *
 * trongdongd is installed with the file capability
 *   setcap cap_sys_ptrace,cap_bpf,cap_perfmon,cap_net_admin+ep trongdongd
 * (no inherited/ambient flags: CapInh and CapAmb stay 0).
 *
 * main() checks CapEff and forks a copy of itself:
 *   - the CHILD keeps only CAP_SYS_PTRACE and dies with main (PR_SET_PDEATHSIG):
 *     it finds the display server itself (connect probe -> SO_PEERCRED),
 *     reports the server pid, installs a base seccomp allowlist, spawns the
 *     worker thread (pidfd_open(server), poll lifecycle, then pin
 *     pidfd_open(args[0] == server) on that thread) and the scanner thread
 *     (pidfd_getfd scan of the server's accepted sockets; the client's own
 *     socket is located in the client process by its UNIX_DIAG peer inode).
 *     For every new client it sends two descriptors to main with SCM_RIGHTS:
 *     the client's socket (SOCKHASH injection target) and the compositor's
 *     accepted socket (used to send wl_keyboard.keymap).
 *   - MAIN drops CAP_SYS_PTRACE, initializes the BPF objects, then drops
 *     its remaining capabilities before starting runtime threads.
 *
 * The addon sees no new channel: active/inactive is the existing
 * control.active field of the shared-memory region (ebpf/shm.h).
 */
#pragma once
#include <cstdint>
#include <functional>

namespace td {

    struct AcquiredClient {
        int      fd = -1;         // client's own socket: SOCKHASH injection target
        int      acceptedFd = -1; // compositor's accepted socket: keymap sendmsg
        uint64_t inode = 0;       // client socket inode (UNIX_DIAG peer of the accepted end)
        int32_t  pid = 0;         // client pid (SO_PEERCRED of the accepted end)
        uint64_t cookie = 0;      // client socket SO_COOKIE
        uint32_t family = 0;      // TD_EBPF_FAMILY_WAYLAND or TD_EBPF_FAMILY_X11
        bool keymapRefresh = false;
    };

    // Prepare while still single-threaded. The child waits for start.
    bool fdAcquirePrepare();
    // PID of the direct child, only needed to authorize shutdown.
    int32_t fdAcquireChildPid();
    // Release the startup gate and start receiving after daemon setup.
    // The callback receives ownership of both descriptors.
    bool fdAcquireStart(std::function<void(AcquiredClient&&)> onClient,
                        std::function<void(int32_t)> onServerChanged = {});
    void fdAcquireNotifyAccept();
    void fdAcquireRefreshKeymaps();
    void fdAcquireStop();

    // Display server pid reported by the acquirer, or 0.
    int32_t fdAcquireServerPid();
    // Display server family: TD_EBPF_FAMILY_WAYLAND / TD_EBPF_FAMILY_X11.
    uint32_t fdAcquireServerFamily();

} // namespace td
