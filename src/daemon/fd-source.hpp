/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include "ebpf/keymap-c.h"

#include "fd-guard.hpp"
#include "ebpf/fd-protocol.h"

#include <sys/socket.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>
#include <thread>
#include <unordered_map>

namespace td {

    // Receives the descriptors the preloaded shim sends over an abstract
    // SOCK_SEQPACKET socket: the client's Wayland/X11 socket (so the SOCKMAP
    // target needs no ptrace access) and the keymap the addon extends for it.
    // The addon is the only server; the shim connects as a client and both
    // sides verify the peer's uid with SO_PEERCRED.
    class EbpfFdSource final {
      public:
        explicit EbpfFdSource(std::string socket_name = {});
        ~EbpfFdSource();

        EbpfFdSource(const EbpfFdSource&)              = delete;
        EbpfFdSource& operator=(const EbpfFdSource&)   = delete;
        EbpfFdSource(EbpfFdSource&&)                   = delete;
        EbpfFdSource&        operator=(EbpfFdSource&&) = delete;

        static EbpfFdSource& instance();

        bool                      start();
        void                      stop();

        // SOCKHASH key (stable socket cookie) for a client socket inode, or 0.
        [[nodiscard]] uint64_t keyForInode(uint64_t inode);
        // First keycode of the Unicode table the shim added, or 0.
        [[nodiscard]] uint32_t keymapBase(uint64_t inode);

        // ASCII routing for the client's own keymap: evdev keycode and shift
        // level for a codepoint, 0 when unknown or the client has no table.
        void asciiLookup(uint64_t inode, uint32_t codepoint, uint32_t& evdev, int& shift);

        // Rebound keycode for a non-ASCII codepoint (in-range, from the
        // client's extended keymap), 0 when the client has no rebind table.
        uint32_t rebindLookup(uint64_t inode, uint32_t codepoint, int* shift = nullptr);
        // Sacrifice policy: 0 = auto (media keys), 1 = media keys, 2 = function
        // keys, 3 = the custom list. The list names xkb keys ("I147").
        void setRebindPolicy(int preset, const std::vector<std::string>& keys);
        void setKeymapPolicy(uint32_t defaultMode, const std::vector<std::pair<std::string, uint8_t>>& apps, uint32_t layout);
        [[nodiscard]] uint8_t keymapModeForInode(uint64_t inode);
        [[nodiscard]] uint8_t keymapVariantForInode(uint64_t inode);
        [[nodiscard]] bool keymapReady(uint64_t inode);
        [[nodiscard]] uint8_t keymapMode(uint64_t inode);
        // Keymap extension is only performed while eBPF mode is active.
        void setActive(bool active);
        // The observer reports the wl_keyboard object id and keymap event
        // metadata for a client connection.  The shim uses the exact object id
        // to find the keymap event in the Wayland wire stream.
        void updateKeymapConnection(uint64_t clientInode, uint32_t objectId, uint32_t format, uint32_t size, std::string_view appId = {});
        void updateKeymapConnectionPid(int32_t clientPid, uint32_t objectId, uint32_t format, uint32_t size, std::string_view appId = {}, uint64_t clientInode = 0);
        void updateKeymapAppId(uint64_t clientInode, std::string_view appId);

        // Registration callback into the daemon's SOCKHASH transport.  The
        // fd source never retains the application socket FD.
        using SocketRegistrar   = std::function<bool(int, uint64_t)>;
        using SocketUnregistrar = std::function<void(uint64_t)>;
        void setSocketRegistrar(SocketRegistrar registrar, SocketUnregistrar unregistrar);

        // Pushes a keymap fd to the client's shim: the shim injects it as a
        // fresh wl_keyboard.keymap event on the client's next receive. Used
        // to install rebound keycodes before a burst and restore the stock
        // keymap after it.

        // PID that connected the client socket with this inode, or 0.
        [[nodiscard]] int32_t pidForInode(uint64_t inode);
        // wl_keyboard object id and keymap event metadata for a client inode.
        bool keymapObjectForClientInode(uint64_t clientInode, uint32_t& objectId, uint32_t& format, uint32_t& size);

      private:
        struct Entry {
            int32_t  pid      = 0;
            uint32_t family   = 0;
            uint64_t cookie   = 0;
            uint64_t lastUsed = 0;
        };
        struct PendingKeymap {
            uint32_t base             = 0;
            uint32_t stockHash        = 0;
            uint32_t policyGeneration = 0;
            uint8_t  mode             = 0;
        };
        struct KeymapConnection {
            std::string appId;
            uint32_t objectId        = 0;
            uint32_t format          = 0;
            uint32_t size            = 0;
            uint64_t clientStartTime = 0;
            uint64_t clientInode     = 0;
        };

        void                                             run();
        void                                             handle(int conn, FdGuard receivedFd, const struct td_ebpf_fd_message& payload, int32_t peerPid);
        void                                             initializeKeymapCache();
        void                                             rebuildKeymapCacheLocked();
        void                                             writeKeymapCacheFileLocked();
        void                                             writeAppConfigShmLocked();
        void                                             closeMetadataMapLocked();
        void                                             closeAppConfigMapLocked();
        bool                                             keymapObjectForClientPid(int32_t clientPid, uint32_t& objectId, uint32_t& format, uint32_t& size);
        static uint32_t                                  keymapHash(const std::string& text);
        static uint64_t                                  procStartTime();
        static uint64_t                                  procStartTime(pid_t pid);

        std::string                                      name_;
        int                                              socket_ = -1;
        std::atomic<bool>                                stop_{false};
        std::thread                                      worker_;
        std::mutex                                       mutex_;
        std::unordered_map<uint64_t, Entry>              targets_;
        std::unordered_map<uint64_t, uint32_t>           keymapBase_;
        std::unordered_map<uint64_t, uint8_t>            keymapModes_;
        std::unordered_map<uint64_t, PendingKeymap>      pendingKeymaps_;
        std::unordered_map<uint64_t, td_ascii_table>  asciiTables_;
        std::unordered_map<uint64_t, td_rebind_table> rebindTables_;
        std::unordered_map<uint64_t, KeymapConnection>   keymapConnections_;
        std::unordered_map<uint64_t, KeymapConnection>   keymapConnectionsByPid_;
        int                                              rebindPreset_ = 0;
        std::vector<std::string>                         userRebindKeys_;
        uint32_t                                         keymapDefault_ = 0;
        uint32_t                                         keymapLayout_  = 0;
        std::unordered_map<std::string, uint8_t>         keymapApps_;
        std::atomic<bool>                                active_{false};
        SocketRegistrar                                  registrar_;
        SocketUnregistrar                                unregistrar_;
        uint64_t                                         clock_ = 0;
        std::string                                      defaultStockKeymap_;
        uint32_t                                         defaultStockHash_ = 0;
        uint32_t                                         policyGeneration_ = 1;
        struct CachedKeymap {
            std::string      text;
            uint32_t         base = 0;
            uint32_t         count = 0;
            uint32_t         hash = 0;
            uint32_t         lastWrittenHash = 0;
            td_ascii_table   ascii{};
            td_rebind_table  rebinds{};
            bool             ready = false;
        };
        std::array<CachedKeymap, 4>                      cachedKeymaps_{};
        uint32_t                                         cachedPolicyGeneration_ = 0;
        bool                                             cacheReady_       = false;
        int                                              metadataFd_       = -1;
        void*                                            metadataMap_      = nullptr;
        int                                              appConfigFd_      = -1;
        void*                                            appConfigMap_     = nullptr;
    };

} // namespace td
