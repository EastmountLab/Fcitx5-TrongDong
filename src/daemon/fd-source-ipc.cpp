/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "fcitx/log.hpp"
#include "fd-acquire.hpp"
#include "fd-source.hpp"
#include "wayland-observer.hpp"

#include <cerrno>
#include <chrono>
#include <utility>
#include <vector>

namespace td {

    EbpfFdSource& EbpfFdSource::instance() {
        // Never destroyed: the singletons are constructed in dependency order
        // (keyboard -> observer -> fd-source) and would otherwise be destroyed
        // in reverse while the keyboard's shutdown() still calls into them.
        static EbpfFdSource* source = new EbpfFdSource();
        return *source;
    }

    EbpfFdSource::~EbpfFdSource() {
        stop();
    }

    bool EbpfFdSource::start() {
        if (worker_.joinable())
            return true;
        initializeKeymapCache();
        stop_.store(false, std::memory_order_release);
        worker_ = std::thread(&EbpfFdSource::run, this);
        return true;
    }

    void EbpfFdSource::stop() {
        stop_.store(true, std::memory_order_release);
        cv_.notify_all();
        if (worker_.joinable())
            worker_.join();
        SocketUnregistrar                          unregistrar;
        std::vector<std::pair<uint64_t, uint64_t>> entries;
        {
            std::scoped_lock lock(mutex_);
            unregistrar = unregistrar_;
            for (const auto& [inode, entry] : targets_) {
                if (entry.cookie != 0U)
                    entries.emplace_back(inode, entry.cookie);
            }
            targets_.clear();
            keymapBase_.clear();
            keymapModes_.clear();
            asciiTables_.clear();
            rebindTables_.clear();
            keymapConnections_.clear();
            pendingSends_.clear();
        }
        for (const auto& [inode, cookie] : entries) {
            if (unregistrar)
                unregistrar(cookie);
            EbpfWaylandObserver::instance().untrackClientInode(inode);
        }
    }

    void EbpfFdSource::run() {
        uint64_t lastReap = 0;
        while (!stop_.load(std::memory_order_acquire)) {
            {
                std::unique_lock lock(mutex_);
                cv_.wait_for(lock, std::chrono::milliseconds(50), [&] {
                    if (stop_.load(std::memory_order_acquire))
                        return true;
                    for (const auto& [inode, pending] : pendingSends_) {
                        (void)pending;
                        const auto connection = keymapConnections_.find(inode);
                        if (connection != keymapConnections_.end() && connection->second.objectId != 0U)
                            return true;
                    }
                    return false;
                });
            }
            if (stop_.load(std::memory_order_acquire))
                break;
            const uint64_t now = nowMs();
            if (fdAcquireServerPid() == 0) {
                // The compositor exited: a held accepted descriptor would keep
                // its clients connected without a server, so release them.
                std::scoped_lock lock(mutex_);
                if (!pendingSends_.empty()) {
                    TD_INFO("fd-source: display server gone; releasing held client sockets");
                    pendingSends_.clear();
                }
            }
            std::vector<uint64_t> inodes;
            {
                std::scoped_lock lock(mutex_);
                inodes.reserve(pendingSends_.size());
                for (const auto& [inode, pending] : pendingSends_) {
                    (void)pending;
                    inodes.push_back(inode);
                }
            }
            for (const uint64_t inode : inodes) {
                uint32_t   objectId = 0;
                uint32_t   format = 0;
                uint32_t   size = 0;
                const bool haveObject = keymapObjectForClientInode(inode, objectId, format, size);
                bool       drop = false;
                bool       ready = false;
                {
                    std::scoped_lock lock(mutex_);
                    const auto       it = pendingSends_.find(inode);
                    if (it == pendingSends_.end())
                        continue;
                    const int     fd = it->second.acceptedFd.get();
                    char          probe = 0;
                    const ssize_t peek = recv(fd, &probe, 1, MSG_PEEK | MSG_DONTWAIT);
                    if (peek == 0 ||
                        (peek < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR))
                        drop = true;
                    // Keep holding the accepted descriptor until the client's
                    // wl_keyboard object id is observed (the app may not be
                    // focused yet); it is released on client close, when the
                    // compositor exits, or after the keymap is sent.
                    if (haveObject) {
                        if (it->second.objectSeenMs == 0)
                            it->second.objectSeenMs = now;
                        if (format != 0U || now - it->second.objectSeenMs >= kKeymapObjectGraceMs)
                            ready = true;
                    }
                }
                if (drop) {
                    {
                        std::scoped_lock lock(mutex_);
                        pendingSends_.erase(inode);
                    }
                    TD_DEBUG("fd-source: keymap pending dropped inode=" + std::to_string(inode));
                    continue;
                }
                if (ready && !installKeymapForInode(inode)) {
                    std::scoped_lock lock(mutex_);
                    pendingSends_.erase(inode);
                    TD_DEBUG("fd-source: keymap install failed inode=" + std::to_string(inode));
                }
            }
            if (now - lastReap >= 200U) {
                lastReap = now;
                reapDeadTargets();
            }
        }
    }

} // namespace td
