/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "fd-source.hpp"
#include "auto-keymap/auto-keymap.hpp"
#include "auto-keymap/unicode-table.h"
#include "ebpf/fd-protocol.h"
#include "ebpf/keymap-c.h"
#include "fcitx/log.hpp"
#include "fd-acquire.hpp"
#include "keymap.hpp"

#include "wayland-observer.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <poll.h>
#include <string>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <unordered_set>
#include <vector>

namespace td {
namespace {

constexpr size_t kMaxTargets = 1024U;

} // namespace

uint64_t EbpfFdSource::nowMs() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count());
}

uint64_t EbpfFdSource::keyForInode(uint64_t inode) {
    std::scoped_lock lock(mutex_);
    const auto it = targets_.find(inode);
    if (it == targets_.end())
        return 0U;
    // Every lookup refreshes the entry: the focused application is asked
    // for on every replacement, so it is never the one evicted.
    it->second.lastUsed = ++clock_;
    return it->second.cookie;
}

int32_t EbpfFdSource::pidForInode(uint64_t inode) {
    std::scoped_lock lock(mutex_);
    const auto it = targets_.find(inode);
    if (it == targets_.end())
        return 0;
    return it->second.pid;
}

uint32_t EbpfFdSource::keymapBase(uint64_t inode) {
    std::scoped_lock lock(mutex_);
    const auto it = installedKeymaps_.find(inode);
    if (it == installedKeymaps_.end())
        return 0U;
    const auto target = targets_.find(inode);
    if (target != targets_.end())
        target->second.lastUsed = ++clock_;
    return it->second.base;
}

uint32_t EbpfFdSource::installedKeymapCount(uint64_t inode) {
    std::scoped_lock lock(mutex_);
    const auto it = installedKeymaps_.find(inode);
    if (it == installedKeymaps_.end() || !it->second.keymap)
        return 0U;
    return it->second.keymap->count;
}

void EbpfFdSource::asciiLookup(uint64_t inode, uint32_t codepoint, uint32_t& evdev, int& shift) {
    evdev = 0;
    shift = 0;
    std::scoped_lock lock(mutex_);
    const auto it = installedKeymaps_.find(inode);
    if (it == installedKeymaps_.end() || !it->second.keymap)
        return;
    td_keymap_ascii_find(&it->second.keymap->ascii, codepoint, &evdev, &shift);
}

void EbpfFdSource::setActive(bool active) {
    const bool previous = active_.exchange(active, std::memory_order_acq_rel);
    if (previous == active)
        return;
    // Keymap state is per-client and outlives focus changes: an
    // application receives wl_keyboard.keymap once, so wiping it when the
    // focused application is not an eBPF one would permanently break that
    // client when focus returns.  active_ only gates injection/demand.
}

bool EbpfFdSource::sendKeymapEvent(int fd, uint32_t objectId, const std::string& text) {
    const int memory = static_cast<int>(syscall(SYS_memfd_create, "trongdong-keymap", MFD_CLOEXEC));
    if (memory < 0)
        return false;
    if (ftruncate(memory, static_cast<off_t>(text.size())) != 0 ||
        pwrite(memory, text.data(), text.size(), 0) != static_cast<ssize_t>(text.size())) {
        close(memory);
        return false;
    }
    /* wl_keyboard.keymap: object id, (size<<16)|opcode 0, format XKB_V1, size,
     * and the memfd travels in a SCM_RIGHTS control message. */
    uint32_t keymapEvent[4] = {objectId, (16U << 16) | 0U, 1U, static_cast<uint32_t>(text.size())};
    struct iovec iov{.iov_base = keymapEvent, .iov_len = sizeof(keymapEvent)};
    struct msghdr header{};
    header.msg_iov = &iov;
    header.msg_iovlen = 1;
    std::array<char, CMSG_SPACE(sizeof(int))> control{};
    header.msg_control = control.data();
    header.msg_controllen = control.size();
    struct cmsghdr* cmsg = CMSG_FIRSTHDR(&header);
    if (cmsg == nullptr) {
        close(memory);
        return false;
    }
    cmsg->cmsg_level = SOL_SOCKET;
    cmsg->cmsg_type = SCM_RIGHTS;
    cmsg->cmsg_len = CMSG_LEN(sizeof(int));
    std::memcpy(CMSG_DATA(cmsg), &memory, sizeof(memory));
    ssize_t sent = -1;
    const auto deadline = nowMs() + 100U;
    for (;;) {
        sent = sendmsg(fd, &header, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (sent >= 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR))
            break;
        const auto now = nowMs();
        if (now >= deadline)
            break;
        if (errno == EINTR)
            continue;
        pollfd writable{.fd = fd, .events = POLLOUT | POLLRDHUP, .revents = 0};
        const int ready = poll(&writable, 1, static_cast<int>(deadline - now));
        if (ready < 0 && errno == EINTR)
            continue;
        if (ready <= 0 || (writable.revents & (POLLERR | POLLHUP | POLLRDHUP | POLLNVAL)))
            break;
    }
    close(memory);
    return sent == static_cast<ssize_t>(sizeof(keymapEvent));
}

bool EbpfFdSource::installKeymapForInode(uint64_t inode,
                                         const std::shared_ptr<FdGuard>& acceptedFd) {
    const auto [mode, codec] = keymapSelectionForInode(inode);
    uint32_t objectId = 0;
    uint32_t format = 0;
    uint32_t size = 0;
    if (!keymapObjectForClientInode(inode, objectId, format, size) || objectId == 0U)
        return false;
    const auto cached = ensureKeymap(mode, codec);
    if (!cached || cached->text.empty()) {
        TD_DEBUG("fd-source: keymap not ready mode=" + std::to_string(mode) +
                 " codec=" + std::to_string(codec));
        return false;
    }
    uint64_t nativeRevision = 0;
    {
        std::scoped_lock lock(mutex_);
        const auto it = pendingSends_.find(inode);
        const auto target = targets_.find(inode);
        const auto connection = keymapConnections_.find(inode);
        if (it == pendingSends_.end() || it->second.acceptedFd != acceptedFd ||
            target == targets_.end() || connection == keymapConnections_.end() ||
            connection->second.objectId != objectId)
            return false;
        nativeRevision = connection->second.nativeRevision;
        if (it->second.refresh && (!connection->second.lifetimeKnown || nativeRevision == 0 ||
                                   nativeRevision <= target->second.sentNativeRevision))
            return false;
    }
    const bool sent = sendKeymapEvent(acceptedFd->get(), objectId, cached->text);
    if (!sent) {
        TD_DEBUG("fd-source: keymap sendmsg failed inode=" + std::to_string(inode));
        return false;
    }
    {
        std::scoped_lock lock(mutex_);
        const auto it = pendingSends_.find(inode);
        const auto target = targets_.find(inode);
        const auto connection = keymapConnections_.find(inode);
        if (it == pendingSends_.end() || it->second.acceptedFd != acceptedFd ||
            target == targets_.end() || connection == keymapConnections_.end() ||
            connection->second.objectId != objectId ||
            connection->second.nativeRevision != nativeRevision)
            return false;
        target->second.sentNativeRevision = nativeRevision;
        target->second.refreshPending = false;
        installedKeymaps_[inode] = InstalledKeymap{cached, cached->base, mode, codec};
        pendingSends_.erase(it);
    }
    TD_DEBUG("fd-source: keymap installed inode=" + std::to_string(inode) +
             " object=" + std::to_string(objectId) + " base=" + std::to_string(cached->base) +
             " count=" + std::to_string(cached->count) + " mode=" + std::to_string(mode) +
             " codec=" + std::to_string(codec) + " size=" + std::to_string(cached->text.size()));
    return true;
}

bool EbpfFdSource::installAcquiredClient(uint64_t inode, int32_t pid, uint32_t family, int clientFd,
                                         int acceptedFd, bool keymapRefresh) {
    FdGuard clientGuard(clientFd);
    FdGuard acceptedGuard(acceptedFd);
    if (inode == 0U || pid <= 0 || clientFd < 0)
        return false;
    // fcitx5's own UI and Xwayland's Wayland connection are not focus
    // targets; never register their sockets or track their inodes.
    if (EbpfWaylandObserver::instance().isExcludedClientPid(pid))
        return false;
    uint64_t cookie = 0;
    socklen_t cookieLen = sizeof(cookie);
    if (getsockopt(clientFd, SOL_SOCKET, SO_COOKIE, &cookie, &cookieLen) != 0 ||
        cookieLen != sizeof(cookie) || cookie == 0U)
        return false;
    uint64_t acceptedInode = 0;
    if (acceptedGuard.isValid()) {
        struct stat status{};
        if (fstat(acceptedFd, &status) == 0 && S_ISSOCK(status.st_mode))
            acceptedInode = static_cast<uint64_t>(status.st_ino);
    }
    if (keymapRefresh) {
        std::scoped_lock lock(mutex_);
        const auto target = targets_.find(inode);
        if (stop_.load(std::memory_order_acquire) || family != TD_EBPF_FAMILY_WAYLAND ||
            !acceptedInode || target == targets_.end() || !target->second.refreshPending ||
            target->second.pid != pid || target->second.family != family ||
            target->second.cookie != cookie || target->second.acceptedInode != acceptedInode ||
            pendingSends_.contains(inode))
            return false;
        pendingSends_[inode] = PendingSend{
            .acceptedFd = std::make_shared<FdGuard>(std::move(acceptedGuard)),
            .deadlineMs = nowMs() + kKeymapObjectGraceMs,
            .refresh = true,
        };
        wakeLocked();
        return true;
    }
    SocketRegistrar registrar;
    SocketUnregistrar unregistrar;
    {
        std::scoped_lock lock(mutex_);
        registrar = registrar_;
        unregistrar = unregistrar_;
    }
    if (registrar && !registrar(clientFd, cookie)) {
        TD_DEBUG("fd-source: registerSocket failed inode=" + std::to_string(inode));
        return false;
    }
    // The SOCKHASH map now owns the kernel socket reference; clientGuard
    // closes our descriptor when this function returns.
    // acceptedFd is the display server's accepted socket (obtained from
    // its fd table); its inode is the ground truth peer identity for a
    // non-dumpable compositor.
    if (acceptedInode)
        EbpfWaylandObserver::instance().noteAcceptedInode(inode, acceptedInode);

    uint64_t evictedInode = 0;
    uint64_t evictedCookie = 0;
    {
        std::scoped_lock lock(mutex_);
        if (targets_.size() >= kMaxTargets && !targets_.contains(inode)) {
            auto oldest = targets_.begin();
            for (auto it = targets_.begin(); it != targets_.end(); ++it)
                if (it->second.lastUsed < oldest->second.lastUsed)
                    oldest = it;
            evictedInode = oldest->first;
            evictedCookie = oldest->second.cookie;
            installedKeymaps_.erase(evictedInode);
            keymapConnections_.erase(evictedInode);
            if (pendingSends_.erase(evictedInode) != 0U)
                wakeLocked();
            targets_.erase(oldest);
        }
        targets_[inode] = Entry{.pid = pid,
                                .family = family,
                                .cookie = cookie,
                                .lastUsed = ++clock_,
                                .acceptedInode = acceptedInode};
    }
    if (evictedCookie != 0U) {
        if (unregistrar)
            unregistrar(evictedCookie);
        EbpfWaylandObserver::instance().untrackClientInode(evictedInode);
    }
    // Publish the target before arming its exit cleanup.
    EbpfWaylandObserver::instance().trackClientInode(inode, pid, cookie);
    EbpfWaylandObserver::instance().noteClientSocket(inode, pid, family == TD_EBPF_FAMILY_X11);
    if (family == TD_EBPF_FAMILY_WAYLAND && acceptedGuard.isValid()) {
        std::scoped_lock lock(mutex_);
        const auto target = targets_.find(inode);
        if (!stop_.load(std::memory_order_acquire) && target != targets_.end() &&
            target->second.cookie == cookie) {
            auto& pending = pendingSends_[inode];
            pending = PendingSend{
                .acceptedFd = std::make_shared<FdGuard>(std::move(acceptedGuard)),
                .deadlineMs = nowMs() + kKeymapSendTimeoutMs,
            };
            wakeLocked();
        }
    }
    TD_DEBUG("fd-source: acquired client inode=" + std::to_string(inode) +
             " pid=" + std::to_string(pid) + " family=" + std::to_string(family));
    return true;
}

bool EbpfFdSource::retireTarget(uint64_t inode, uint64_t cookie) {
    if (cookie == 0U)
        return false;
    SocketUnregistrar unregistrar;
    {
        std::scoped_lock lock(mutex_);
        const auto it = targets_.find(inode);
        if (it == targets_.end() || it->second.cookie != cookie)
            return false;
        unregistrar = unregistrar_;
        installedKeymaps_.erase(inode);
        keymapConnections_.erase(inode);
        if (pendingSends_.erase(inode) != 0U)
            wakeLocked();
        targets_.erase(it);
    }
    if (unregistrar)
        unregistrar(cookie);
    TD_DEBUG("fd-source: retired closed target");
    return true;
}

void EbpfFdSource::setSocketRegistrar(SocketRegistrar registrar, SocketUnregistrar unregistrar) {
    std::scoped_lock lock(mutex_);
    registrar_ = std::move(registrar);
    unregistrar_ = std::move(unregistrar);
}

void EbpfFdSource::setKeymapPolicy(uint32_t defaultMode, uint32_t defaultCodec,
                                   const std::vector<AppKeymapPolicy>& apps) {
    bool refresh = false;
    {
        std::scoped_lock lock(mutex_);
        if (!policy_.update(defaultMode, defaultCodec, apps))
            return;
        // Policy changes choose the next map to send.  Existing clients keep
        // the keymap they already received until the refresh replaces it.
        // Bump the connection's native revision so the refresh path treats
        // the new map as a fresh keymap event instead of a duplicate.
        for (auto& [inode, target] : targets_) {
            if (target.acceptedInode == 0 || target.family != TD_EBPF_FAMILY_WAYLAND)
                continue;
            target.refreshPending = true;
            if (const auto connection = keymapConnections_.find(inode);
                connection != keymapConnections_.end())
                connection->second.nativeRevision = ++nativeRevision_;
            refresh = true;
        }
    }
    if (refresh)
        fdAcquireRefreshKeymaps();
}

std::pair<uint8_t, uint8_t> EbpfFdSource::keymapSelectionForInode(uint64_t inode) {
    std::string app = EbpfWaylandObserver::instance().appIdForClientInode(inode);
    std::scoped_lock lock(mutex_);
    if (app.empty()) {
        if (const auto it = keymapConnections_.find(inode); it != keymapConnections_.end())
            app = it->second.appId;
    }
    return policy_.select(app);
}

uint8_t EbpfFdSource::keymapModeForInode(uint64_t inode) {
    return keymapSelectionForInode(inode).first;
}

uint8_t EbpfFdSource::codecForInode(uint64_t inode) {
    return keymapSelectionForInode(inode).second;
}

std::optional<uint8_t> EbpfFdSource::installedKeymapMode(uint64_t inode) {
    std::scoped_lock lock(mutex_);
    const auto it = installedKeymaps_.find(inode);
    if (it == installedKeymaps_.end())
        return std::nullopt;
    return it->second.mode;
}

std::optional<uint8_t> EbpfFdSource::installedKeymapCodec(uint64_t inode) {
    std::scoped_lock lock(mutex_);
    const auto it = installedKeymaps_.find(inode);
    if (it == installedKeymaps_.end())
        return std::nullopt;
    return it->second.codec;
}

uint32_t EbpfFdSource::rebindLookup(uint64_t inode, uint32_t codepoint, int* mods) {
    std::scoped_lock lock(mutex_);
    const auto it = installedKeymaps_.find(inode);
    if (it == installedKeymaps_.end() || !it->second.keymap)
        return 0;
    const auto& table = it->second.keymap->rebinds;
    const uint32_t evdev = td_keymap_rebind_find(&table, codepoint);
    if (mods != nullptr && evdev != 0U) {
        *mods = 0;
        const uint32_t count =
            table.count > TD_CODEC_INVENTORY_MAX ? TD_CODEC_INVENTORY_MAX : table.count;
        for (uint32_t i = 0; i < count; ++i)
            if (table.codepoints[i] == codepoint) {
                *mods = table.mods[i];
                break;
            }
    }
    return evdev;
}

void EbpfFdSource::updateKeymapConnection(uint64_t clientInode, uint32_t objectId, uint32_t format,
                                          uint32_t size, std::string_view appId) {
    if (clientInode == 0U || objectId == 0U)
        return;
    bool refresh = false;
    {
        std::scoped_lock lock(mutex_);
        auto& connection = keymapConnections_[clientInode];
        const bool appChanged = !appId.empty() && connection.appId != appId;
        if (!appId.empty())
            connection.appId.assign(appId);
        // Keep the first wl_keyboard object on a connection as the primary
        // focus/injection target.  Firefox/GTK create auxiliary keyboard
        // objects later; they must not redirect focus/injection away from
        // the primary object.
        if (connection.objectId == 0U) {
            connection.objectId = objectId;
            connection.lifetimeKnown = format == 0U;
        }
        connection.clientInode = clientInode;
        if (connection.objectId == objectId && format != 0U && size != 0U) {
            connection.format = format;
            connection.size = size;
            connection.nativeRevision = ++nativeRevision_;
        }
        if (connection.objectId == objectId) {
            const auto target = targets_.find(clientInode);
            if (target != targets_.end() && target->second.acceptedInode != 0 &&
                target->second.family == TD_EBPF_FAMILY_WAYLAND &&
                !pendingSends_.contains(clientInode) &&
                !installedKeymaps_.contains(clientInode)) {
                // The accepted-fd send window can expire before a late keymap
                // object id is learned (pre-existing/missed get_keyboard).
                // Re-acquire the accepted fd so the extended keymap is sent.
                target->second.refreshPending = true;
                if (connection.nativeRevision == 0U)
                    connection.nativeRevision = ++nativeRevision_;
                refresh = true;
            }
        }
        if (appChanged) {
            const auto [mode, codec] = policy_.select(connection.appId);
            const auto installed = installedKeymaps_.find(clientInode);
            if (installed != installedKeymaps_.end() &&
                (installed->second.mode != mode || installed->second.codec != codec)) {
                const auto target = targets_.find(clientInode);
                if (target != targets_.end() && target->second.acceptedInode != 0 &&
                    target->second.family == TD_EBPF_FAMILY_WAYLAND) {
                    target->second.refreshPending = true;
                    connection.nativeRevision = ++nativeRevision_;
                    refresh = true;
                }
            }
        }
        while (keymapConnections_.size() > TD_EBPF_KEYMAP_CACHE_MAX_CONNECTIONS) {
            auto victim = keymapConnections_.begin();
            if (victim->first == clientInode)
                ++victim;
            if (victim == keymapConnections_.end())
                break;
            keymapConnections_.erase(victim);
        }
        if (pendingSends_.contains(clientInode))
            wakeLocked();
    }
    if (refresh)
        fdAcquireRefreshKeymaps();
}

void EbpfFdSource::recoverKeymapConnection(uint64_t clientInode, uint32_t objectId,
                                           std::string_view appId) {
    if (clientInode == 0U || objectId == 0U)
        return;
    bool refresh = false;
    {
        std::scoped_lock lock(mutex_);
        auto& connection = keymapConnections_[clientInode];
        if (!appId.empty() && connection.appId != appId)
            connection.appId.assign(appId);
        const bool newlyKnown = connection.objectId == 0U;
        if (newlyKnown) {
            connection.objectId = objectId;
            connection.lifetimeKnown = true;
            if ((connection.format == 0U || connection.size == 0U) && !baseKeymap_.empty()) {
                // The client's own keymap event was missed; report the base
                // keymap size so the pending send skips the 500 ms grace and
                // the keymap metadata is valid for later refreshes.
                connection.format = 1U;
                connection.size = static_cast<uint32_t>(baseKeymap_.size() + 1U);
            }
            connection.nativeRevision = ++nativeRevision_;
        }
        const auto target = targets_.find(clientInode);
        if (newlyKnown && target != targets_.end() && target->second.acceptedInode != 0 &&
            target->second.family == TD_EBPF_FAMILY_WAYLAND &&
            !pendingSends_.contains(clientInode) &&
            !installedKeymaps_.contains(clientInode)) {
            target->second.refreshPending = true;
            connection.nativeRevision = ++nativeRevision_;
            refresh = true;
        }
        if (pendingSends_.contains(clientInode))
            wakeLocked();
    }
    if (refresh)
        fdAcquireRefreshKeymaps();
}

bool EbpfFdSource::plausibleKeymapEvent(uint32_t format, uint32_t size) {
    if (format != 1U || size == 0U || size > (4U << 20U))
        return false;
    std::scoped_lock lock(mutex_);
    if (baseKeymap_.empty())
        return false;
    const auto matches = [size](size_t known) {
        return size == known || size + 1U == known || size == known + 1U;
    };
    if (matches(baseKeymap_.size()))
        return true;
    for (const auto& variant : cachedKeymaps_)
        for (const auto& entry : variant)
            if (entry && !entry->text.empty() && matches(entry->text.size()))
                return true;
    return false;
}

void EbpfFdSource::forgetKeymapObject(uint64_t inode, uint32_t objectId) {
    std::scoped_lock lock(mutex_);
    const auto current = keymapConnections_.find(inode);
    if (current == keymapConnections_.end() || (objectId && current->second.objectId != objectId))
        return;
    keymapConnections_.erase(current);
    installedKeymaps_.erase(inode);
    if (const auto pending = pendingSends_.find(inode);
        pending != pendingSends_.end() && pending->second.refresh) {
        pendingSends_.erase(pending);
        wakeLocked();
    }
}

void EbpfFdSource::invalidateKeymapRefresh(uint64_t inode) {
    std::scoped_lock lock(mutex_);
    const auto current = keymapConnections_.find(inode);
    if (current != keymapConnections_.end())
        current->second.lifetimeKnown = false;
    const auto pending = pendingSends_.find(inode);
    if (pending != pendingSends_.end() && pending->second.refresh) {
        pendingSends_.erase(pending);
        wakeLocked();
    }
}

void EbpfFdSource::updateKeymapAppId(uint64_t clientInode, std::string_view appId) {
    if (clientInode == 0U || appId.empty())
        return;
    bool refresh = false;
    {
        std::scoped_lock lock(mutex_);
        const auto it = keymapConnections_.find(clientInode);
        if (it == keymapConnections_.end() || it->second.appId == appId)
            return;
        it->second.appId.assign(appId);
        const auto [mode, codec] = policy_.select(appId);
        const auto installed = installedKeymaps_.find(clientInode);
        if (installed != installedKeymaps_.end() &&
            (installed->second.mode != mode || installed->second.codec != codec)) {
            const auto target = targets_.find(clientInode);
            if (target != targets_.end() && target->second.acceptedInode != 0 &&
                target->second.family == TD_EBPF_FAMILY_WAYLAND) {
                target->second.refreshPending = true;
                it->second.nativeRevision = ++nativeRevision_;
                refresh = true;
            }
        }
    }
    if (refresh)
        fdAcquireRefreshKeymaps();
}

bool EbpfFdSource::keymapObjectForClientInode(uint64_t clientInode, uint32_t& objectId,
                                              uint32_t& format, uint32_t& size) {
    std::scoped_lock lock(mutex_);
    const auto it = keymapConnections_.find(clientInode);
    if (it == keymapConnections_.end() || it->second.objectId == 0U)
        return false;
    objectId = it->second.objectId;
    format = it->second.format;
    size = it->second.size;
    return true;
}

void EbpfFdSource::updateKeymapCache(std::string_view base, bool changed) {
    bool refresh = false;
    {
        std::scoped_lock lock(mutex_);
        baseKeymap_.assign(base.data(), base.size());
        ++baseRevision_;
        for (auto& variant : cachedKeymaps_)
            for (auto& entry : variant)
                entry.reset();
        cacheReady_ = !baseKeymap_.empty();
        if (changed) {
            // Existing destinations may have received the compositor's
            // native replacement. Never emit using stale routes.
            for (auto& [inode, connection] : keymapConnections_) {
                (void)inode;
                if (connection.objectId != 0U)
                    connection.nativeRevision = ++nativeRevision_;
            }
            for (auto& [inode, target] : targets_) {
                (void)inode;
                if (target.acceptedInode != 0 && target.family == TD_EBPF_FAMILY_WAYLAND) {
                    target.refreshPending = true;
                    refresh = true;
                }
            }
            installedKeymaps_.clear();
        }
    }
    if (refresh)
        fdAcquireRefreshKeymaps();
}

std::shared_ptr<const EbpfFdSource::CachedKeymap> EbpfFdSource::ensureKeymap(uint8_t mode,
                                                                             uint8_t codec) {
    if (mode >= TD_EBPF_KEYMAP_VARIANT_COUNT || codec >= TD_CODEC_COUNT)
        return nullptr;
    {
        std::scoped_lock lock(mutex_);
        if (auto& cached = cachedKeymaps_[mode][codec]; cached && cached->ready)
            return cached;
    }
    std::string base;
    uint64_t revision = 0;
    {
        std::scoped_lock lock(mutex_);
        base = baseKeymap_;
        revision = baseRevision_;
    }
    if (base.empty())
        return nullptr;
    const auto* inventory = td_codec_inventory(codec);
    if (!inventory || inventory->count == 0U)
        return nullptr;
    auto built = std::make_shared<CachedKeymap>();
    built->codec = codec;
    built->count = inventory->count;
    if (mode == TD_EBPF_KEYMAP_VARIANT_AUTO) {
        auto map = buildAutoKeymap(base, static_cast<Codec>(codec));
        if (!map.text.empty() && map.keys.size() == inventory->count) {
            size_t index = 0;
            for (const auto& [cp, key] : map.keys) {
                if (cp >= 32U && cp <= 126U) {
                    built->ascii.keycode[cp - 32U] = key.keycode;
                    built->ascii.shift[cp - 32U] = static_cast<uint8_t>(key.mods);
                } else {
                    if (index >= TD_CODEC_INVENTORY_MAX)
                        return nullptr;
                    built->rebinds.codepoints[index] = cp;
                    built->rebinds.evdevs[index] = key.keycode;
                    built->rebinds.mods[index++] = static_cast<uint8_t>(key.mods);
                }
            }
            built->rebinds.count = static_cast<uint32_t>(index);
            built->text = std::move(map.text);
            built->text.push_back('\0');
            built->base = 0;
            built->ready = true;
        }
    } else {
        char* raw = nullptr;
        size_t length = 0;
        const int status =
            td_keymap_add_inventory(base.data(), base.size(), inventory->codepoints,
                                    inventory->count, codec, &raw, &length, &built->base);
        const std::unique_ptr<char, decltype(&free)> text(raw, free);
        if (status == 0 && text) {
            built->text.assign(text.get(), length);
            built->text.push_back('\0');
            (void)td_keymap_ascii_build(base.data(), base.size(), &built->ascii);
            built->ready = true;
        }
    }
    if (!built->ready)
        return nullptr;
    {
        std::scoped_lock lock(mutex_);
        if (baseRevision_ != revision)
            return nullptr;
        cachedKeymaps_[mode][codec] = built;
    }
    return built;
}

void EbpfFdSource::initializeKeymapCache() {
    (void)monitor_.start();
    const auto base = monitor_.take();
    updateKeymapCache(base ? std::string_view(*base) : std::string_view{}, false);
}

} // namespace td
