/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include "ebpf/keymap-c.h"

#include "ebpf/fd-protocol.h"
#include "fd-guard.hpp"

#include <sys/socket.h>

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace td {

    // Tracks the client sockets the privileged acquirer (fd-acquire) hands
    // over.  Each client socket is registered in the SOCKHASH transport (the
    // injection target); the compositor's accepted socket is kept only until
    // the client's wl_keyboard object id is observed on the wire, then the
    // extended keymap is sent as a wl_keyboard.keymap event and the accepted
    // descriptor is closed.  A held accepted descriptor would keep the client
    // connection alive after the compositor closes it, so it is also released
    // when the client or the compositor dies.
    class EbpfFdSource final {
      public:
        EbpfFdSource() = default;
        ~EbpfFdSource();

        EbpfFdSource(const EbpfFdSource&) = delete;
        EbpfFdSource& operator=(const EbpfFdSource&) = delete;
        EbpfFdSource(EbpfFdSource&&) = delete;
        EbpfFdSource& operator=(EbpfFdSource&&) = delete;

        static EbpfFdSource& instance();

        bool start();
        void stop();

        // SOCKHASH key (stable socket cookie) for a client socket inode, or 0.
        [[nodiscard]] uint64_t keyForInode(uint64_t inode);
        // First keycode of the Unicode table added to the client keymap, or 0.
        [[nodiscard]] uint32_t keymapBase(uint64_t inode);

        // ASCII routing for the client's own keymap: evdev keycode and shift
        // level for a codepoint, 0 when unknown or the client has no table.
        void asciiLookup(uint64_t inode, uint32_t codepoint, uint32_t& evdev, int& shift);

        // Rebound keycode for a non-ASCII codepoint (in-range, from the
        // client's extended keymap), 0 when the client has no rebind table.
        uint32_t rebindLookup(uint64_t inode, uint32_t codepoint, int* shift = nullptr);
        // Sacrifice policy: 0 = auto (media keys), 1 = media keys, 2 = function
        // keys, 3 = the custom list. The list names xkb keys ("I147").
        void                  setRebindPolicy(int preset, const std::vector<std::string>& keys);
        void                  setKeymapPolicy(uint32_t                                            defaultMode,
                                              const std::vector<std::pair<std::string, uint8_t>>& apps, uint32_t layout);
        [[nodiscard]] uint8_t keymapModeForInode(uint64_t inode);
        [[nodiscard]] uint8_t keymapVariantForInode(uint64_t inode);
        [[nodiscard]] bool    keymapReady(uint64_t inode);
        [[nodiscard]] uint8_t keymapMode(uint64_t inode);
        // Keymap extension is only performed while eBPF mode is active.
        void setActive(bool active);
        // The observer reports the wl_keyboard object id and keymap event
        // metadata for a client connection.
        void updateKeymapConnection(uint64_t clientInode, uint32_t objectId, uint32_t format,
                                    uint32_t size, std::string_view appId = {});
        void updateKeymapAppId(uint64_t clientInode, std::string_view appId);

        // Registration callback into the daemon's SOCKHASH transport.  The
        // fd source never retains the client socket FD.
        using SocketRegistrar = std::function<bool(int, uint64_t)>;
        using SocketUnregistrar = std::function<void(uint64_t)>;
        void setSocketRegistrar(SocketRegistrar registrar, SocketUnregistrar unregistrar);

        // A client connection acquired by the privileged helper (fd-acquire):
        // clientFd is the client's own socket (SOCKHASH target) and acceptedFd
        // is the compositor's accepted socket (keymap sendmsg).  Takes
        // ownership of both descriptors.
        bool installAcquiredClient(uint64_t inode, int32_t pid, uint32_t family, int clientFd,
                                   int acceptedFd);

        // PID that connected the client socket with this inode, or 0.
        [[nodiscard]] int32_t pidForInode(uint64_t inode);
        // wl_keyboard object id and keymap event metadata for a client inode.
        bool keymapObjectForClientInode(uint64_t clientInode, uint32_t& objectId, uint32_t& format,
                                        uint32_t& size);

      private:
        struct Entry {
            int32_t  pid = 0;
            uint32_t family = 0;
            uint64_t cookie = 0;
            uint64_t lastUsed = 0;
        };
        struct KeymapConnection {
            std::string appId;
            uint32_t    objectId = 0;
            uint32_t    format = 0;
            uint32_t    size = 0;
            uint64_t    clientInode = 0;
        };
        struct PendingSend {
            FdGuard  acceptedFd;
            int32_t  pid = 0;
            uint32_t family = 0;
            uint64_t deadlineMs = 0;
            uint64_t objectSeenMs = 0;
        };
        struct CachedKeymap {
            std::string     text;
            uint32_t        base = 0;
            uint32_t        count = 0;
            td_ascii_table  ascii{};
            td_rebind_table rebinds{};
            bool            ready = false;
        };

        static constexpr uint64_t kKeymapSendTimeoutMs = 5000U;
        // If the compositor's keymap event was not observed on the wire (the
        // connection was tracked late), send ours anyway after this grace.
        static constexpr uint64_t kKeymapObjectGraceMs = 500U;

        void            run();
        void            initializeKeymapCache();
        void            rebuildKeymapCacheLocked();
        bool            installKeymapForInode(uint64_t inode);
        bool            sendKeymapEvent(int fd, uint32_t objectId, const std::string& text);
        void            reapDeadTargets();
        static uint64_t nowMs();

        std::atomic<bool>                              stop_{false};
        std::thread                                    worker_;
        std::mutex                                     mutex_;
        std::condition_variable                        cv_;
        std::unordered_map<uint64_t, Entry>            targets_;
        std::unordered_map<uint64_t, uint32_t>         keymapBase_;
        std::unordered_map<uint64_t, uint8_t>          keymapModes_;
        std::unordered_map<uint64_t, td_ascii_table>   asciiTables_;
        std::unordered_map<uint64_t, td_rebind_table>  rebindTables_;
        std::unordered_map<uint64_t, KeymapConnection> keymapConnections_;
        std::unordered_map<uint64_t, PendingSend>      pendingSends_;
        int                                            rebindPreset_ = 0;
        std::vector<std::string>                       userRebindKeys_;
        uint32_t                                       keymapDefault_ = 0;
        uint32_t                                       keymapLayout_ = 0;
        std::unordered_map<std::string, uint8_t>       keymapApps_;
        std::atomic<bool>                              active_{false};
        SocketRegistrar                                registrar_;
        SocketUnregistrar                              unregistrar_;
        uint64_t                                       clock_ = 0;
        std::string                                    defaultStockKeymap_;
        uint32_t                                       policyGeneration_ = 1;
        std::array<CachedKeymap, 4>                    cachedKeymaps_{};
        bool                                           cacheReady_ = false;
    };

} // namespace td
