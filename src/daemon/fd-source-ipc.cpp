/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "fcitx/log.hpp"
#include "fd-source.hpp"
#include "wayland-observer.hpp"

#include <algorithm>
#include <cerrno>
#include <poll.h>
#include <sys/eventfd.h>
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

EbpfFdSource::~EbpfFdSource() { stop(); }

bool EbpfFdSource::start() {
    if (worker_.joinable())
        return true;
    initializeKeymapCache();
    {
        std::scoped_lock lock(mutex_);
        wakeFd_.reset(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));
        if (!wakeFd_.isValid())
            return false;
        stop_.store(false, std::memory_order_release);
    }
    worker_ = std::thread(&EbpfFdSource::run, this);
    return true;
}

void EbpfFdSource::stop() {
    {
        std::scoped_lock lock(mutex_);
        stop_.store(true, std::memory_order_release);
        wakeLocked();
    }
    if (worker_.joinable())
        worker_.join();
    monitor_.stop();
    SocketUnregistrar unregistrar;
    std::vector<std::pair<uint64_t, uint64_t>> entries;
    {
        std::scoped_lock lock(mutex_);
        unregistrar = unregistrar_;
        for (const auto& [inode, entry] : targets_) {
            if (entry.cookie != 0U)
                entries.emplace_back(inode, entry.cookie);
        }
        targets_.clear();
        installedKeymaps_.clear();
        keymapConnections_.clear();
        pendingSends_.clear();
        wakeFd_.reset();
    }
    for (const auto& [inode, cookie] : entries) {
        if (unregistrar)
            unregistrar(cookie);
        EbpfWaylandObserver::instance().untrackClientInode(inode);
    }
}

void EbpfFdSource::wakeLocked() {
    if (!wakeFd_.isValid())
        return;
    const uint64_t wake = 1;
    while (write(wakeFd_.get(), &wake, sizeof(wake)) < 0 && errno == EINTR) {
    }
}

void EbpfFdSource::notifyDisplayServerExit() {
    std::scoped_lock lock(mutex_);
    if (pendingSends_.empty())
        return;
    pendingSends_.clear();
    wakeLocked();
    TD_INFO("fd-source: display server gone; releasing held client sockets");
}

void EbpfFdSource::run() {
    struct Watch {
        uint64_t inode;
        std::shared_ptr<FdGuard> fd;
    };
    std::vector<Watch> watched;
    std::vector<pollfd> pollFds;
    std::vector<std::pair<uint64_t, std::weak_ptr<FdGuard>>> ready;
    uint64_t nextMonitorRetryMs = monitor_.fd() < 0 ? nowMs() + 1000U : UINT64_MAX;
    while (!stop_.load(std::memory_order_acquire)) {
        uint64_t due = UINT64_MAX;
        {
            std::scoped_lock lock(mutex_);
            uint64_t wake;
            while (read(wakeFd_.get(), &wake, sizeof(wake)) < 0 && errno == EINTR) {
            }
            const auto now = nowMs();
            if (monitor_.fd() < 0)
                due = std::min(due, nextMonitorRetryMs);
            pollFds.push_back({.fd = wakeFd_.get(), .events = POLLIN, .revents = 0});
            pollFds.push_back({.fd = monitor_.fd(), .events = POLLIN, .revents = 0});
            for (auto& [inode, pending] : pendingSends_) {
                watched.push_back({inode, pending.acceptedFd});
                pollFds.push_back(
                    {.fd = pending.acceptedFd->get(), .events = POLLRDHUP, .revents = 0});
                due = std::min(due, pending.deadlineMs);
                const auto connection = keymapConnections_.find(inode);
                if (connection == keymapConnections_.end() || connection->second.objectId == 0U)
                    continue;
                if (pending.refresh) {
                    const auto target = targets_.find(inode);
                    if (target != targets_.end() && connection->second.lifetimeKnown &&
                        connection->second.nativeRevision > target->second.sentNativeRevision)
                        due = std::min(due, now);
                    continue;
                }
                if (pending.objectSeenMs == 0)
                    pending.objectSeenMs = now;
                due = std::min(due, connection->second.format != 0U
                                        ? now
                                        : pending.objectSeenMs + kKeymapObjectGraceMs);
            }
        }
        if (stop_.load(std::memory_order_acquire))
            break;
        const auto beforePoll = nowMs();
        const int timeout =
            due == UINT64_MAX ? -1 : (due <= beforePoll ? 0 : static_cast<int>(due - beforePoll));
        const int result = poll(pollFds.data(), pollFds.size(), timeout);
        if (result < 0 && errno != EINTR) {
            // An unexpected poll failure cannot leave accepted FDs held.
            {
                std::scoped_lock lock(mutex_);
                stop_.store(true, std::memory_order_release);
                pendingSends_.clear();
            }
            TD_WARN("fd-source: pending socket wait failed");
            break;
        }
        if (result >= 0 && !stop_.load(std::memory_order_acquire)) {
            const auto monitorEvents = pollFds[1].revents;
            if (monitorEvents & (POLLERR | POLLHUP | POLLNVAL)) {
                monitor_.stop();
                nextMonitorRetryMs = nowMs() + 1000U;
                TD_WARN("fd-source: Wayland keymap monitor disconnected; will retry");
            } else if (monitorEvents & POLLIN) {
                if (!monitor_.dispatch()) {
                    monitor_.stop();
                    nextMonitorRetryMs = nowMs() + 1000U;
                    TD_WARN("fd-source: Wayland keymap monitor failed; will retry");
                } else if (const auto base = monitor_.take()) {
                    updateKeymapCache(*base, true);
                    TD_INFO("fd-source: refreshed Wayland base keymap bytes=" << base->size());
                }
            }
            if (monitor_.fd() < 0 && nowMs() >= nextMonitorRetryMs) {
                if (monitor_.start()) {
                    const auto base = monitor_.take();
                    if (base) {
                        updateKeymapCache(*base, false);
                        TD_INFO("fd-source: Wayland keymap monitor ready; base keymap bytes="
                                << base->size());
                        nextMonitorRetryMs = UINT64_MAX;
                    } else {
                        TD_WARN("fd-source: Wayland keymap monitor connected without a keymap");
                        monitor_.stop();
                        nextMonitorRetryMs = nowMs() + 1000U;
                    }
                } else {
                    TD_WARN("fd-source: Wayland keymap monitor unavailable; retrying");
                    nextMonitorRetryMs = nowMs() + 1000U;
                }
            }
            std::scoped_lock lock(mutex_);
            if (stop_.load(std::memory_order_acquire))
                break;
            const auto now = nowMs();
            for (size_t i = 0; i < watched.size(); ++i) {
                const auto& watch = watched[i];
                const auto pending = pendingSends_.find(watch.inode);
                if (pending == pendingSends_.end() || pending->second.acceptedFd != watch.fd)
                    continue;
                if ((pollFds[i + 2].revents & (POLLERR | POLLHUP | POLLRDHUP | POLLNVAL)) ||
                    now >= pending->second.deadlineMs) {
                    pendingSends_.erase(pending);
                    TD_DEBUG("fd-source: keymap pending dropped inode=" +
                             std::to_string(watch.inode));
                    continue;
                }
                const auto connection = keymapConnections_.find(watch.inode);
                if (connection == keymapConnections_.end() || connection->second.objectId == 0U)
                    continue;
                if (pending->second.refresh) {
                    const auto target = targets_.find(watch.inode);
                    if (target != targets_.end() && connection->second.lifetimeKnown &&
                        connection->second.nativeRevision > target->second.sentNativeRevision)
                        ready.emplace_back(watch.inode, watch.fd);
                    continue;
                }
                if (pending->second.objectSeenMs == 0)
                    pending->second.objectSeenMs = now;
                if (connection->second.format != 0U ||
                    now - pending->second.objectSeenMs >= kKeymapObjectGraceMs)
                    ready.emplace_back(watch.inode, watch.fd);
            }
        }
        watched.clear(); // Release disappeared descriptors before sending any keymaps.
        pollFds.clear();
        for (const auto& [inode, weak] : ready) {
            if (stop_.load(std::memory_order_acquire))
                break;
            const auto fd = weak.lock();
            if (fd && !installKeymapForInode(inode, fd)) {
                std::scoped_lock lock(mutex_);
                const auto pending = pendingSends_.find(inode);
                if (pending != pendingSends_.end() && pending->second.acceptedFd == fd)
                    pendingSends_.erase(pending);
                TD_DEBUG("fd-source: keymap install failed inode=" + std::to_string(inode));
            }
        }
        ready.clear();
    }
}

} // namespace td
