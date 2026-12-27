/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "sockmap-transport.hpp"
#include "wayland-observer.hpp"
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <map>
#include <thread>
#include <unordered_set>

namespace td {

    // Independent application-side keyboard emitter. No uinput, XTEST, or AppHook
    // required. All timing and blocking writes are performed off Fcitx's main thread.
    class EbpfKeyboard final {
      public:
        using Completion = std::function<void(int, size_t)>;
        static EbpfKeyboard& instance();
        bool                      start();
        bool                      available() const;
        [[nodiscard]] uint64_t    nextRequestId();
        // `count` backspaces, then `text` typed through the keymap.
        bool emitAsync(uint64_t requestId, size_t count, std::u32string text, Completion done,
                       uint64_t expectedFocusGeneration = 0, uint32_t keymapMode = 0U);
        void cancel(uint64_t requestId);
        void cancelAll();
        // Sacrifice policy for non-ASCII typing: preset 0=auto, 1=media,
        // 2=function keys, 3=custom list of xkb key names.
        void setRebindPolicy(int preset, const std::vector<std::string>& keys);
        void setKeymapPolicy(uint32_t defaultMode,
                             const std::vector<std::pair<std::string, uint8_t>>& apps,
                             uint32_t layout = 0U);
        void setActive(bool active);
        void shutdown();

        EbpfKeyboard(const EbpfKeyboard&)            = delete;
        EbpfKeyboard& operator=(const EbpfKeyboard&) = delete;
        EbpfKeyboard(EbpfKeyboard&&)                 = delete;
        EbpfKeyboard& operator=(EbpfKeyboard&&)      = delete;

      private:
        EbpfKeyboard();
        ~EbpfKeyboard();

        struct Work {
            uint64_t           id    = 0;
            uint64_t           epoch = 0;
            size_t             count = 0;
            std::u32string     text;
            bool               wayland = false;
            EbpfWaylandTarget wl;
            EbpfX11Target     x11;
            uint32_t           x11FocusWindow          = 0;
            uint64_t           expectedFocusGeneration = 0;
            uint8_t            keymapMode = 0;
            Completion         done;
        };
        static bool capture(Work& work);
        bool        emitWayland(const Work& work, size_t& applied, bool& rejectedBeforeSend);
        bool        emitX11(const Work& work, size_t& applied);
        // True once the client has consumed every native byte the server sent, so a
        // synthetic message cannot land inside a partially read Wayland frame.
        bool                         waitForNativeDrain(uint64_t clientInode, std::string* reason = nullptr);
        bool                         waitForNativeDrainRetry(uint64_t clientInode, std::string* reason);
        void                         reportUnavailable(const char* component, int error, const char* requirement);
        bool                         cancelled(const Work& work);
        void                         run();
        int                          execute(const Work& work, size_t& applied);
        uint8_t                      keymapModeFor(uint64_t clientInode);

        std::mutex                   mutex_;
        std::mutex                   transportMutex_;
        std::condition_variable      cv_;
        std::thread                  worker_;
        bool                         stopped_         = false;
        uint64_t                     activeRequestId_ = 0;
        std::deque<Work>             jobs_;
        std::unordered_set<uint64_t> cancelled_;
        std::atomic<uint64_t>        nextId_{1};
        std::atomic<uint64_t>        cancelEpoch_{1};
        std::atomic<bool>            unavailableLogged_{false};
        std::atomic<bool>            available_{false};
        uint32_t                     keymapDefault_ = 0U;
        std::map<std::string, uint8_t> keymapApps_;
        EbpfSockmapTransport        transport_;
    };
} // namespace td
