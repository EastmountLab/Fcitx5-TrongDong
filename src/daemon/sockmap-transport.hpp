/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Raw AF_UNIX ingress transport for pre-encoded X11/Wayland events.
 *
 * Target sockets live in a persistent BPF_MAP_TYPE_SOCKHASH keyed by their
 * stable socket cookie.  The daemon registers a socket with its FD and then
 * closes that FD immediately; the kernel owns the socket reference and
 * removes the entry automatically when the socket is closed.  The verdict
 * program redirects source-socket skbs to the currently active cookie.
 */
#pragma once

#include "fd-guard.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <sys/types.h>

namespace td {

    // One wl_keyboard.key event on the wire: object id, (size << 16 | opcode),
    // serial, time, keycode, state. A wrong size or opcode silently corrupts the
    // client's parser, so the layout lives in one place and is unit-tested.
    inline constexpr size_t kWaylandKeyEventBytes = 24;

    inline void             encodeWaylandKeyEvent(uint32_t keyboardId, uint32_t serial, uint32_t timeMs, uint32_t evdevKey, bool pressed,
                                                  std::array<unsigned char, kWaylandKeyEventBytes>& out) {
        constexpr uint32_t            kKeyOpcode = 3;
        const std::array<uint32_t, 6> words{
            keyboardId, static_cast<uint32_t>((kWaylandKeyEventBytes << 16U) | kKeyOpcode), serial, timeMs, evdevKey, pressed ? 1U : 0U,
        };
        std::memcpy(out.data(), words.data(), sizeof(words));
    }

    class EbpfSockmapTransport final {
      public:
        EbpfSockmapTransport() = default;
        ~EbpfSockmapTransport();

        EbpfSockmapTransport(const EbpfSockmapTransport&)            = delete;
        EbpfSockmapTransport& operator=(const EbpfSockmapTransport&) = delete;
        EbpfSockmapTransport(EbpfSockmapTransport&&)                 = delete;
        EbpfSockmapTransport& operator=(EbpfSockmapTransport&&)      = delete;

        // Creates the source SOCKMAP, target SOCKHASH, active-target map and
        // SK_SKB verdict program.
        [[nodiscard]] int initialize();
        void shutdown();

        // Registers a connected AF_UNIX stream socket under its stable socket
        // cookie.  The map takes its own reference; the caller must close the
        // FD immediately after this returns.
        [[nodiscard]] int registerSocket(int fd, uint64_t key);

        // Removes a socket from the registry.  Normally unnecessary because
        // the kernel removes closed sockets automatically.
        void unregisterSocket(uint64_t key);

        // Selects the SOCKHASH key used by the verdict program for the next
        // burst.  No application FD is retained.
        [[nodiscard]] int setTargetKey(uint64_t key);

        // Send complete pre-encoded X11/Wayland wire bytes to the client's receive path.
        [[nodiscard]] int emitBytes(const void* bytes, size_t length);

        // Number of skbs the verdict program dropped instead of redirecting.
        [[nodiscard]] int redirectFailures();

        // Bytes still sitting on the source socket (verdict did not redirect them).

        // wl_keyboard.key is opcode 3; caller must supply the focused client's
        // negotiated wl_keyboard ID and compositor-compatible serial/time values.
        [[nodiscard]] int emitWaylandTap(uint32_t keyboardId, uint32_t serial, uint32_t timeMs, uint32_t evdevKey);

        // One wl_keyboard.key edge (opcode 3) for an arbitrary keycode.
        [[nodiscard]] int emitRawKey(uint32_t keyboardId, uint32_t serial, uint32_t timeMs, uint32_t keycode, bool pressed);

        // wl_keyboard.modifiers (opcode 4): clears or restores modifier state.
        [[nodiscard]] int emitModifiers(uint32_t keyboardId, uint32_t serial, uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group);
        // Serializes a wl_keyboard.modifiers event (28 bytes) into out.
        static void encodeWaylandModifiers(uint32_t keyboardId, uint32_t serial, uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group, unsigned char* out);

        void        clearTarget();

        // True while the active key still exists in the SOCKHASH registry.
        [[nodiscard]] bool targetAlive();
        [[nodiscard]] bool hasActiveTarget();

      private:
        void       resetLocked();

        std::mutex mutex_;
        FdGuard    sourceMap_;
        FdGuard    targetMap_;
        FdGuard    activeTargetMap_;
        FdGuard    counterMap_;
        FdGuard    program_;
        FdGuard    sourceRx_;
        FdGuard    sourceTx_;
        uint64_t   activeKey_ = 0;
        bool       ready_     = false;
    };

} // namespace td
