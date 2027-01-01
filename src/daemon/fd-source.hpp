/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "wayland-keymap-monitor.hpp"

#include "ebpf/keymap-c.h"
#include "ebpf/policy.hpp"

#include "ebpf/fd-protocol.h"
#include "fd-guard.hpp"
#include "keymap-policy.hpp"

#include <sys/socket.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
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
    void notifyDisplayServerExit();

    // SOCKHASH key (stable socket cookie) for a client socket inode, or 0.
    [[nodiscard]] uint64_t keyForInode(uint64_t inode);
    // First keycode of the codec inventory added to the client keymap, or 0.
    [[nodiscard]] uint32_t keymapBase(uint64_t inode);
    // Number of codepoints in the installed keymap's inventory.
    [[nodiscard]] uint32_t installedKeymapCount(uint64_t inode);

    // ASCII routing for the client's own keymap: evdev keycode and shift
    // level for a codepoint, 0 when unknown or the client has no table.
    void asciiLookup(uint64_t inode, uint32_t codepoint, uint32_t& evdev, int& shift);

    // Rebound keycode for a non-ASCII codepoint (in-range, from the
    // client's extended keymap), 0 when the client has no rebind table.
    uint32_t rebindLookup(uint64_t inode, uint32_t codepoint, int* mods = nullptr);
    // Sacrifice policy: 0 = auto (media keys), 1 = media keys, 2 = function
    // keys, 3 = the custom list. The list names xkb keys ("I147").
    void setKeymapPolicy(uint32_t defaultMode, uint32_t defaultCodec,
                         const std::vector<AppKeymapPolicy>& apps);
    [[nodiscard]] uint8_t keymapModeForInode(uint64_t inode);
    [[nodiscard]] uint8_t codecForInode(uint64_t inode);
    [[nodiscard]] std::optional<uint8_t> installedKeymapMode(uint64_t inode);
    [[nodiscard]] std::optional<uint8_t> installedKeymapCodec(uint64_t inode);
    // Keymap extension is only performed while eBPF mode is active.
    void setActive(bool active);
    // The observer reports the wl_keyboard object id and keymap event
    // metadata for a client connection.
    void updateKeymapConnection(uint64_t clientInode, uint32_t objectId, uint32_t format,
                                uint32_t size, std::string_view appId = {});
    // Recover a wl_keyboard object id learned from server key/modifier events
    // after the client's get_keyboard request was missed. Marks the keymap
    // connection usable immediately and triggers a refresh if the original
    // accepted-fd send already timed out.
    void recoverKeymapConnection(uint64_t clientInode, uint32_t objectId,
                                 std::string_view appId = {});
    // True when a wl_keyboard.keymap event (format,size) matches the base or
    // an extended keymap known to this source. Used to safely adopt a missed
    // wl_keyboard object id from server traffic.
    bool plausibleKeymapEvent(uint32_t format, uint32_t size);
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
                               int acceptedFd, bool keymapRefresh = false);
    void forgetKeymapObject(uint64_t inode, uint32_t objectId);
    void invalidateKeymapRefresh(uint64_t inode);

    // PID that connected the client socket with this inode, or 0.
    [[nodiscard]] int32_t pidForInode(uint64_t inode);
    bool retireTarget(uint64_t inode, uint64_t cookie);
    // wl_keyboard object id and keymap event metadata for a client inode.
    bool keymapObjectForClientInode(uint64_t clientInode, uint32_t& objectId, uint32_t& format,
                                    uint32_t& size);

  private:
    struct Entry {
        int32_t pid = 0;
        uint32_t family = 0;
        uint64_t cookie = 0;
        uint64_t lastUsed = 0;
        uint64_t acceptedInode = 0;
        uint64_t sentNativeRevision = 0;
        bool refreshPending = false;
    };
    struct KeymapConnection {
        std::string appId;
        uint32_t objectId = 0;
        uint32_t format = 0;
        uint32_t size = 0;
        uint64_t clientInode = 0;
        uint64_t nativeRevision = 0;
        bool lifetimeKnown = false;
    };
    struct PendingSend {
        std::shared_ptr<FdGuard> acceptedFd;
        uint64_t deadlineMs = 0;
        uint64_t objectSeenMs = 0;
        bool refresh = false;
    };
    struct CachedKeymap {
        std::string text;
        uint32_t base = 0;
        uint32_t count = 0;
        uint8_t codec = 0;
        td_ascii_table ascii{};
        td_rebind_table rebinds{};
        bool ready = false;
    };
    struct InstalledKeymap {
        std::shared_ptr<const CachedKeymap> keymap;
        uint32_t base = 0;
        uint8_t mode = 0;
        uint8_t codec = 0;
    };

    static constexpr uint64_t kKeymapSendTimeoutMs = 5000U;
    // If the compositor's keymap event was not observed on the wire (the
    // connection was tracked late), send ours anyway after this grace.
    static constexpr uint64_t kKeymapObjectGraceMs = 500U;

    void run();
    void initializeKeymapCache();
    void updateKeymapCache(std::string_view base, bool changed);
    std::shared_ptr<const CachedKeymap> ensureKeymap(uint8_t mode, uint8_t codec);
    std::pair<uint8_t, uint8_t> keymapSelectionForInode(uint64_t inode);
    bool installKeymapForInode(uint64_t inode, const std::shared_ptr<FdGuard>& acceptedFd);
    void wakeLocked();
    bool sendKeymapEvent(int fd, uint32_t objectId, const std::string& text);
    static uint64_t nowMs();

    std::atomic<bool> stop_{false};
    std::thread worker_;
    std::mutex mutex_;
    FdGuard wakeFd_;
    std::unordered_map<uint64_t, Entry> targets_;
    std::unordered_map<uint64_t, InstalledKeymap> installedKeymaps_;
    std::unordered_map<uint64_t, KeymapConnection> keymapConnections_;
    std::unordered_map<uint64_t, PendingSend> pendingSends_;
    KeymapPolicy policy_;
    std::atomic<bool> active_{false};
    SocketRegistrar registrar_;
    SocketUnregistrar unregistrar_;
    uint64_t clock_ = 0;
    uint64_t nativeRevision_ = 0;
    std::string baseKeymap_;
    uint64_t baseRevision_ = 0;
    std::array<std::array<std::shared_ptr<CachedKeymap>, TD_CODEC_COUNT>,
               TD_EBPF_KEYMAP_VARIANT_COUNT>
        cachedKeymaps_{};
    WaylandKeymapMonitor monitor_;
    bool cacheReady_ = false;
};

} // namespace td
