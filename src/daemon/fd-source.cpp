/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "fd-source.hpp"
#include "auto-keymap.hpp"
#include "ebpf/fd-protocol.h"
#include "ebpf/keymap-c.h"
#include "ebpf/unicode-table.h"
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
        const auto       it = targets_.find(inode);
        if (it == targets_.end())
            return 0U;
        // Every lookup refreshes the entry: the focused application is asked
        // for on every replacement, so it is never the one evicted.
        it->second.lastUsed = ++clock_;
        return it->second.cookie;
    }

    int32_t EbpfFdSource::pidForInode(uint64_t inode) {
        std::scoped_lock lock(mutex_);
        const auto       it = targets_.find(inode);
        if (it == targets_.end())
            return 0;
        return it->second.pid;
    }

    uint32_t EbpfFdSource::keymapBase(uint64_t inode) {
        std::scoped_lock lock(mutex_);
        const auto       it = keymapBase_.find(inode);
        if (it == keymapBase_.end())
            return 0U;
        const auto target = targets_.find(inode);
        if (target != targets_.end())
            target->second.lastUsed = ++clock_;
        return it->second;
    }

    void EbpfFdSource::asciiLookup(uint64_t inode, uint32_t codepoint, uint32_t& evdev, int& shift) {
        evdev = 0;
        shift = 0;
        std::scoped_lock lock(mutex_);
        const auto       it = asciiTables_.find(inode);
        if (it == asciiTables_.end())
            return;
        td_keymap_ascii_find(&it->second, codepoint, &evdev, &shift);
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
        uint32_t      keymapEvent[4] = {objectId, (16U << 16) | 0U, 1U, static_cast<uint32_t>(text.size())};
        struct iovec  iov{.iov_base = keymapEvent, .iov_len = sizeof(keymapEvent)};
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
        const uint8_t mode = keymapModeForInode(inode);
        uint32_t      objectId = 0;
        uint32_t      format = 0;
        uint32_t      size = 0;
        if (!keymapObjectForClientInode(inode, objectId, format, size) || objectId == 0U)
            return false;
        std::string     text;
        uint32_t        base = 0;
        td_ascii_table  ascii{};
        td_rebind_table rebinds{};
        uint64_t nativeRevision = 0;
        {
            std::scoped_lock lock(mutex_);
            const auto&      cached = cachedKeymaps_[mode];
            if (!cached.ready || cached.text.empty()) {
                TD_DEBUG("fd-source: keymap not ready mode=" + std::to_string(mode));
                return false;
            }
            text = cached.text;
            base = cached.base;
            ascii = cached.ascii;
            rebinds = cached.rebinds;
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
        const bool sent = sendKeymapEvent(acceptedFd->get(), objectId, text);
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
            keymapBase_[inode] = base;
            keymapModes_[inode] = mode;
            asciiTables_[inode] = ascii;
            rebindTables_[inode] = rebinds;
            pendingSends_.erase(it);
        }
        TD_DEBUG("fd-source: keymap installed inode=" + std::to_string(inode) +
                 " object=" + std::to_string(objectId) + " base=" + std::to_string(base) +
                 " size=" + std::to_string(text.size()));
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
        uint64_t  cookie = 0;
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
        SocketRegistrar   registrar;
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
                keymapBase_.erase(evictedInode);
                keymapModes_.erase(evictedInode);
                asciiTables_.erase(evictedInode);
                rebindTables_.erase(evictedInode);
                keymapConnections_.erase(evictedInode);
                if (pendingSends_.erase(evictedInode) != 0U)
                    wakeLocked();
                targets_.erase(oldest);
            }
            targets_[inode] =
                Entry{.pid = pid, .family = family, .cookie = cookie, .lastUsed = ++clock_,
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
            if (!stop_.load(std::memory_order_acquire) && target != targets_.end() && target->second.cookie == cookie) {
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
            keymapBase_.erase(inode);
            keymapModes_.erase(inode);
            asciiTables_.erase(inode);
            rebindTables_.erase(inode);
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

    void EbpfFdSource::setKeymapPolicy(uint32_t                                            defaultMode,
                                       const std::vector<std::pair<std::string, uint8_t>>& apps) {
        std::scoped_lock                         lock(mutex_);
        std::unordered_map<std::string, uint8_t> nextApps;
        for (const auto& [app, mode] : apps)
            if (!app.empty() && mode < TD_EBPF_KEYMAP_VARIANT_COUNT)
                nextApps[app] = mode;
        if (defaultMode >= TD_EBPF_KEYMAP_VARIANT_COUNT)
            defaultMode = TD_EBPF_KEYMAP_VARIANT_AUTO;
        if (keymapDefault_ == defaultMode && keymapApps_ == nextApps)
            return;
        keymapDefault_ = defaultMode;
        keymapApps_ = std::move(nextApps);
    }

    uint8_t EbpfFdSource::keymapModeForInode(uint64_t inode) {
        const std::string app = EbpfWaylandObserver::instance().appIdForClientInode(inode);
        std::scoped_lock  lock(mutex_);
        if (const auto it = keymapApps_.find(app); it != keymapApps_.end())
            return it->second;
        return static_cast<uint8_t>(keymapDefault_);
    }

    bool EbpfFdSource::keymapReady(uint64_t inode) {
        std::scoped_lock lock(mutex_);
        return keymapModes_.contains(inode);
    }

    uint8_t EbpfFdSource::keymapMode(uint64_t inode) {
        std::scoped_lock lock(mutex_);
        const auto       it = keymapModes_.find(inode);
        return it == keymapModes_.end() ? 0U : it->second;
    }

    uint32_t EbpfFdSource::rebindLookup(uint64_t inode, uint32_t codepoint, int* mods) {
        std::scoped_lock lock(mutex_);
        const auto       it = rebindTables_.find(inode);
        if (it == rebindTables_.end())
            return 0;
        const uint32_t evdev = td_keymap_rebind_find(&it->second, codepoint);
        if (mods != nullptr && evdev != 0U) {
            *mods = 0;
            for (int i = 0; i < TD_EBPF_REBIND_COUNT; ++i)
                if (it->second.codepoints[i] == codepoint) {
                    *mods = it->second.mods[i];
                    break;
                }
        }
        return evdev;
    }

    void EbpfFdSource::updateKeymapConnection(uint64_t clientInode, uint32_t objectId, uint32_t format,
                                              uint32_t size, std::string_view appId) {
        if (clientInode == 0U || objectId == 0U)
            return;
        {
            std::scoped_lock lock(mutex_);
            auto&            connection = keymapConnections_[clientInode];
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
    }

    void EbpfFdSource::forgetKeymapObject(uint64_t inode, uint32_t objectId) {
        std::scoped_lock lock(mutex_);
        const auto current = keymapConnections_.find(inode);
        if (current == keymapConnections_.end() || (objectId && current->second.objectId != objectId))
            return;
        keymapConnections_.erase(current);
        keymapBase_.erase(inode);
        keymapModes_.erase(inode);
        asciiTables_.erase(inode);
        rebindTables_.erase(inode);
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
        std::scoped_lock lock(mutex_);
        const auto       it = keymapConnections_.find(clientInode);
        if (it != keymapConnections_.end() && it->second.appId != appId)
            it->second.appId.assign(appId);
    }

    bool EbpfFdSource::keymapObjectForClientInode(uint64_t clientInode, uint32_t& objectId,
                                                  uint32_t& format, uint32_t& size) {
        std::scoped_lock lock(mutex_);
        const auto       it = keymapConnections_.find(clientInode);
        if (it == keymapConnections_.end() || it->second.objectId == 0U)
            return false;
        objectId = it->second.objectId;
        format = it->second.format;
        size = it->second.size;
        return true;
    }

    void EbpfFdSource::updateKeymapCache(std::string_view base, bool changed) {
        CachedKeymap automatic{};
        if (!base.empty()) {
            auto map = buildAutoKeymap(base);
            if (!map.text.empty() && map.keys.size() == TD_EBPF_UNICODE_COUNT) {
                size_t index = 0;
                for (const auto& [cp, key] : map.keys) {
                    if (cp >= 32U && cp <= 126U) {
                        automatic.ascii.keycode[cp - 32U] = key.keycode;
                        automatic.ascii.shift[cp - 32U] = static_cast<uint8_t>(key.mods);
                    } else {
                        automatic.rebinds.codepoints[index] = cp;
                        automatic.rebinds.evdevs[index] = key.keycode;
                        automatic.rebinds.mods[index++] = static_cast<uint8_t>(key.mods);
                    }
                }
                automatic.text = std::move(map.text);
                automatic.text.push_back('\0');
                automatic.count = TD_EBPF_UNICODE_COUNT;
                automatic.ready = true;
            }
        }
        CachedKeymap extended{};
        if (!base.empty()) {
            char* raw = nullptr;
            size_t length = 0;
            const int status = td_keymap_add_unicode(base.data(), base.size(), &raw, &length, &extended.base);
            const std::unique_ptr<char, decltype(&free)> text(raw, free);
            if (status == 0 && text) {
                extended.text.assign(text.get(), length);
                extended.text.push_back('\0');
                extended.count = TD_EBPF_UNICODE_COUNT;
                (void)td_keymap_ascii_build(base.data(), base.size(), &extended.ascii);
                extended.ready = true;
            }
        }
        bool refresh = false;
        {
            std::scoped_lock lock(mutex_);
            cachedKeymaps_[TD_EBPF_KEYMAP_VARIANT_AUTO] = std::move(automatic);
            cachedKeymaps_[TD_EBPF_KEYMAP_VARIANT_EXTENDED] = std::move(extended);
            cacheReady_ = cachedKeymaps_[TD_EBPF_KEYMAP_VARIANT_AUTO].ready ||
                          cachedKeymaps_[TD_EBPF_KEYMAP_VARIANT_EXTENDED].ready;
            if (!cachedKeymaps_[TD_EBPF_KEYMAP_VARIANT_AUTO].ready)
                TD_DEBUG("fd-source: Auto unavailable for the compositor keymap");
            if (changed) {
                // Existing destinations may have received the compositor's
                // native replacement. Never emit using stale routes.
                for (const auto& [inode, mode] : keymapModes_) {
                    const auto target = targets_.find(inode);
                    if (target != targets_.end() && target->second.acceptedInode != 0 &&
                        target->second.family == TD_EBPF_FAMILY_WAYLAND && cachedKeymaps_[mode].ready) {
                        target->second.refreshPending = true;
                        refresh = true;
                    }
                }
                keymapModes_.clear();
                keymapBase_.clear();
                asciiTables_.clear();
                rebindTables_.clear();
            }
        }
        if (refresh)
            fdAcquireRefreshKeymaps();
    }

    void EbpfFdSource::initializeKeymapCache() {
        (void)monitor_.start();
        const auto base = monitor_.take();
        updateKeymapCache(base ? std::string_view(*base) : std::string_view{}, false);
    }

} // namespace td
