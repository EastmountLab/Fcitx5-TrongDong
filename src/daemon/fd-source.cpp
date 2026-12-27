/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "fd-source.hpp"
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
#include <fcntl.h>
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

    static std::vector<std::string>
    resolveRebindKeys(int preset, const std::vector<std::string>& custom, const std::string& text);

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
        for (int attempt = 0; attempt < 100; ++attempt) {
            sent = sendmsg(fd, &header, MSG_NOSIGNAL | MSG_DONTWAIT);
            if (sent >= 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR))
                break;
            struct timespec pause{.tv_sec = 0, .tv_nsec = 1000000L};
            nanosleep(&pause, nullptr);
        }
        close(memory);
        return sent == static_cast<ssize_t>(sizeof(keymapEvent));
    }

    bool EbpfFdSource::installKeymapForInode(uint64_t inode) {
        const uint8_t mode = keymapModeForInode(inode);
        const uint8_t variant = keymapVariantForInode(inode);
        uint32_t      objectId = 0;
        uint32_t      format = 0;
        uint32_t      size = 0;
        if (!keymapObjectForClientInode(inode, objectId, format, size) || objectId == 0U)
            return false;
        std::string     text;
        uint32_t        base = 0;
        td_ascii_table  ascii{};
        td_rebind_table rebinds{};
        int             dupFd = -1;
        {
            std::scoped_lock lock(mutex_);
            const auto&      cached = cachedKeymaps_[variant];
            if (!cached.ready || cached.text.empty()) {
                TD_DEBUG("fd-source: keymap variant not ready variant=" + std::to_string(variant));
                return false;
            }
            text = cached.text;
            base = cached.base;
            ascii = cached.ascii;
            rebinds = cached.rebinds;
            const auto it = pendingSends_.find(inode);
            if (it == pendingSends_.end())
                return false;
            dupFd = fcntl(it->second.acceptedFd.get(), F_DUPFD_CLOEXEC, 0);
        }
        if (dupFd < 0)
            return false;
        const bool sent = sendKeymapEvent(dupFd, objectId, text);
        close(dupFd);
        if (!sent) {
            TD_DEBUG("fd-source: keymap sendmsg failed inode=" + std::to_string(inode));
            return false;
        }
        {
            std::scoped_lock lock(mutex_);
            keymapBase_[inode] = base;
            keymapModes_[inode] = mode;
            asciiTables_[inode] = ascii;
            rebindTables_[inode] = rebinds;
            pendingSends_.erase(inode); // closes the accepted descriptor
        }
        TD_DEBUG("fd-source: keymap installed inode=" + std::to_string(inode) +
                 " object=" + std::to_string(objectId) + " base=" + std::to_string(base) +
                 " size=" + std::to_string(text.size()));
        return true;
    }

    bool EbpfFdSource::installAcquiredClient(uint64_t inode, int32_t pid, uint32_t family, int clientFd,
                                             int acceptedFd) {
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
        if (acceptedFd >= 0) {
            struct stat acceptedStat{};
            if (fstat(acceptedFd, &acceptedStat) == 0 && S_ISSOCK(acceptedStat.st_mode))
                EbpfWaylandObserver::instance().noteAcceptedInode(inode, static_cast<uint64_t>(acceptedStat.st_ino));
        }
        EbpfWaylandObserver::instance().trackClientInode(inode, pid);
        EbpfWaylandObserver::instance().noteClientSocket(inode, pid, family == TD_EBPF_FAMILY_X11);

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
                pendingSends_.erase(evictedInode);
                targets_.erase(oldest);
            }
            targets_[inode] =
                Entry{.pid = pid, .family = family, .cookie = cookie, .lastUsed = ++clock_};
            if (family == TD_EBPF_FAMILY_WAYLAND && acceptedGuard.isValid()) {
                PendingSend pending;
                pending.acceptedFd.reset(acceptedGuard.release());
                pending.pid = pid;
                pending.family = family;
                pending.deadlineMs = nowMs() + kKeymapSendTimeoutMs;
                pendingSends_[inode] = std::move(pending);
            }
        }
        if (evictedCookie != 0U) {
            if (unregistrar)
                unregistrar(evictedCookie);
            EbpfWaylandObserver::instance().untrackClientInode(evictedInode);
        }
        cv_.notify_all();
        TD_DEBUG("fd-source: acquired client inode=" + std::to_string(inode) +
                 " pid=" + std::to_string(pid) + " family=" + std::to_string(family));
        return true;
    }

    void EbpfFdSource::reapDeadTargets() {
        std::vector<std::pair<uint64_t, int32_t>> entries;
        {
            std::scoped_lock lock(mutex_);
            entries.reserve(targets_.size());
            for (const auto& [inode, entry] : targets_)
                entries.emplace_back(inode, entry.pid);
        }
        for (const auto& [inode, pid] : entries) {
            const int pfd = static_cast<int>(syscall(SYS_pidfd_open, pid, 0));
            bool      dead = false;
            if (pfd < 0) {
                dead = errno == ESRCH;
            } else {
                struct pollfd probe{.fd = pfd, .events = 0, .revents = 0};
                const int     rc = poll(&probe, 1, 0);
                close(pfd);
                dead = rc > 0 && (probe.revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) != 0;
            }
            if (!dead)
                continue;
            uint64_t          cookie = 0;
            SocketUnregistrar unregistrar;
            {
                std::scoped_lock lock(mutex_);
                const auto       it = targets_.find(inode);
                if (it == targets_.end())
                    continue;
                cookie = it->second.cookie;
                unregistrar = unregistrar_;
                keymapBase_.erase(inode);
                keymapModes_.erase(inode);
                asciiTables_.erase(inode);
                rebindTables_.erase(inode);
                keymapConnections_.erase(inode);
                pendingSends_.erase(inode);
                targets_.erase(it);
            }
            if (unregistrar && cookie != 0U)
                unregistrar(cookie);
            EbpfWaylandObserver::instance().untrackClientInode(inode);
            TD_DEBUG("fd-source: client pid=" + std::to_string(pid) +
                     " exited; released inode=" + std::to_string(inode));
        }
    }

    void EbpfFdSource::setSocketRegistrar(SocketRegistrar registrar, SocketUnregistrar unregistrar) {
        std::scoped_lock lock(mutex_);
        registrar_ = std::move(registrar);
        unregistrar_ = std::move(unregistrar);
    }

    void EbpfFdSource::setRebindPolicy(int preset, const std::vector<std::string>& keys) {
        std::scoped_lock lock(mutex_);
        if (rebindPreset_ == preset && userRebindKeys_ == keys)
            return;
        rebindPreset_ = preset;
        userRebindKeys_ = keys;
        ++policyGeneration_;
        // Already-extended clients keep their old table until they reconnect;
        // dropping the recorded base makes the next keymap event re-extend.
        keymapBase_.clear();
        keymapModes_.clear();
        rebindTables_.clear();
        rebuildKeymapCacheLocked();
    }

    void EbpfFdSource::setKeymapPolicy(uint32_t                                            defaultMode,
                                       const std::vector<std::pair<std::string, uint8_t>>& apps,
                                       uint32_t                                            layout) {
        std::scoped_lock                         lock(mutex_);
        std::unordered_map<std::string, uint8_t> nextApps;
        for (const auto& [app, mode] : apps)
            if (!app.empty())
                nextApps[app] = mode;
        if (keymapDefault_ == defaultMode && keymapLayout_ == layout && keymapApps_ == nextApps)
            return;
        keymapDefault_ = defaultMode;
        keymapLayout_ = layout;
        keymapApps_ = std::move(nextApps);
        ++policyGeneration_;
        keymapBase_.clear();
        keymapModes_.clear();
        rebindTables_.clear();
        rebuildKeymapCacheLocked();
    }

    uint8_t EbpfFdSource::keymapModeForInode(uint64_t inode) {
        const std::string app = EbpfWaylandObserver::instance().appIdForClientInode(inode);
        std::scoped_lock  lock(mutex_);
        if (app.empty())
            return keymapDefault_ == 2U ? 2U : 1U; // unknown app: hybrid fallback, or global Compose
        if (const auto it = keymapApps_.find(app); it != keymapApps_.end())
            return it->second;
        return static_cast<uint8_t>(keymapDefault_);
    }

    uint8_t EbpfFdSource::keymapVariantForInode(uint64_t inode) {
        const std::string app = EbpfWaylandObserver::instance().appIdForClientInode(inode);
        std::scoped_lock  lock(mutex_);
        if (app.empty())
            return keymapDefault_ == 2U ? TD_EBPF_KEYMAP_VARIANT_COMPOSE
                                        : TD_EBPF_KEYMAP_VARIANT_HYBRID;
        uint8_t mode = static_cast<uint8_t>(keymapDefault_);
        if (const auto it = keymapApps_.find(app); it != keymapApps_.end())
            mode = it->second;
        if (mode == 2U)
            return TD_EBPF_KEYMAP_VARIANT_COMPOSE;
        if (keymapLayout_ == 1U)
            return TD_EBPF_KEYMAP_VARIANT_HYBRID;
        return mode == 1U ? TD_EBPF_KEYMAP_VARIANT_REBIND : TD_EBPF_KEYMAP_VARIANT_EXTENDED;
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

    /* Resolves the sacrifice policy against the stock keymap text: the preset
     * selects whole families (media/consumer keys, function keys), the custom
     * list names individual keys. Returns the resolved xkb key names. */
    static std::vector<std::string>
    resolveRebindKeys(int preset, const std::vector<std::string>& custom, const std::string& text) {
        if (preset == 3)
            return custom;
        struct Candidate {
            std::string name;
            uint32_t    evdev = 0;
            bool        media = false;
            bool        fkey = false;
            bool        safe = false;
        };
        std::vector<Candidate> candidates;
        const size_t           keycodes_end = td_keymap_section_end(text.data(), text.size(), "xkb_keycodes");
        if (keycodes_end == 0)
            return {};
        for (size_t pos = 0; pos < keycodes_end;) {
            size_t line_end = pos;
            while (line_end < keycodes_end && text[line_end] != '\n')
                ++line_end;
            size_t scan = pos;
            while (scan < line_end && (text[scan] == '\t' || text[scan] == ' '))
                ++scan;
            if (scan < line_end && text[scan] == '<') {
                const size_t name_begin = scan + 1;
                size_t       name_end = name_begin;
                while (name_end < line_end && text[name_end] != '>')
                    ++name_end;
                if (name_end < line_end && text[name_end] == '>') {
                    const std::string name(text.substr(name_begin, name_end - name_begin));
                    uint32_t          evdev = 0;
                    const size_t      eq = text.find('=', name_end);
                    if (eq != std::string::npos && eq < line_end) {
                        const size_t digits = text.find_first_not_of(" \t", eq + 1);
                        if (digits != std::string::npos && digits < line_end) {
                            const unsigned long raw = strtoul(text.c_str() + digits, nullptr, 10);
                            if (raw >= 8UL && raw <= 263UL)
                                evdev = static_cast<uint32_t>(raw) - 8U;
                        }
                    }
                    if (evdev >= 8U && evdev <= 255U && evdev != 119U) {
                        const bool media = name.compare(0, 1, "I") == 0;
                        const bool fkey = name.compare(0, 2, "FK") == 0;
                        candidates.push_back({.name = name,
                                              .evdev = evdev,
                                              .media = media,
                                              .fkey = fkey,
                                              .safe = td_keymap_client_safe_evdev(evdev) != 0});
                    }
                }
            }
            pos = line_end + 1;
        }
        std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
            if (a.safe != b.safe)
                return a.safe;
            return a.evdev > b.evdev;
        });
        std::vector<std::string>        out;
        std::unordered_set<std::string> seen;
        auto                            append = [&](const Candidate& candidate) {
            if (seen.insert(candidate.name).second)
                out.push_back(candidate.name);
        };
        auto appendFamily = [&](int family) {
            for (const auto& candidate : candidates) {
                const bool match =
                    family == 1 ? candidate.media
                                : (family == 2 ? candidate.fkey : (candidate.media || candidate.fkey));
                if (match)
                    append(candidate);
            }
        };
        // Chromium only accepts keycodes present in its DomCode table; put
        // those safe targets first for every non-custom preset.
        for (const auto& candidate : candidates)
            if (candidate.safe)
                append(candidate);
        if (preset == 1) {
            appendFamily(1);
            appendFamily(2);
        } else if (preset == 2) {
            appendFamily(2);
            appendFamily(1);
        } else {
            appendFamily(0);
        }
        // A family preset may not contain enough keys for all Vietnamese
        // pairs.  Fill the remainder from the other declared in-range keys so
        // the generated routing table never silently drops characters.
        for (const auto& candidate : candidates)
            append(candidate);
        return out;
    }

    uint32_t EbpfFdSource::rebindLookup(uint64_t inode, uint32_t codepoint, int* shift) {
        std::scoped_lock lock(mutex_);
        const auto       it = rebindTables_.find(inode);
        if (it == rebindTables_.end())
            return 0;
        const uint32_t evdev = td_keymap_rebind_find(&it->second, codepoint);
        if (shift != nullptr && evdev != 0U) {
            *shift = 0;
            for (int i = 0; i < TD_EBPF_REBIND_COUNT; ++i)
                if (it->second.codepoints[i] == codepoint) {
                    *shift = it->second.shifts[i];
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
            if (connection.objectId == 0U)
                connection.objectId = objectId;
            connection.clientInode = clientInode;
            if (format != 0U)
                connection.format = format;
            if (size != 0U)
                connection.size = size;
            while (keymapConnections_.size() > TD_EBPF_KEYMAP_CACHE_MAX_CONNECTIONS) {
                auto victim = keymapConnections_.begin();
                if (victim->first == clientInode)
                    ++victim;
                if (victim == keymapConnections_.end())
                    break;
                keymapConnections_.erase(victim);
            }
        }
        cv_.notify_all();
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

    void EbpfFdSource::rebuildKeymapCacheLocked() {
        cacheReady_ = false;
        for (auto& cached : cachedKeymaps_)
            cached = {};
        if (defaultStockKeymap_.empty())
            return;
        td_ascii_table ascii{};
        (void)td_keymap_ascii_build(defaultStockKeymap_.data(), defaultStockKeymap_.size(), &ascii);
        const std::vector<std::string> resolved =
            resolveRebindKeys(rebindPreset_, userRebindKeys_, defaultStockKeymap_);
        std::vector<const char*> keyPtrs;
        keyPtrs.reserve(resolved.size());
        for (const auto& key : resolved)
            keyPtrs.push_back(key.c_str());
        auto buildVariant = [&](int variant) -> bool {
            auto& cached = cachedKeymaps_[variant];
            if (variant == TD_EBPF_KEYMAP_VARIANT_COMPOSE) {
                const auto& compose = composeKeymap();
                if (compose.text.empty())
                    return false;
                cached.text = compose.text;
                cached.text.push_back('\0');
                cached.base = 0;
                cached.count = TD_EBPF_UNICODE_COUNT;
                cached.rebinds = {};
                cached.ascii = ascii;
                cached.ready = true;
                return true;
            }
            int buildMode = TD_KEYMAP_MODE_HYBRID;
            if (variant == TD_EBPF_KEYMAP_VARIANT_REBIND)
                buildMode = TD_KEYMAP_MODE_REBIND;
            else if (variant == TD_EBPF_KEYMAP_VARIANT_EXTENDED)
                buildMode = TD_KEYMAP_MODE_EXTENDED;
            char*                  raw = nullptr;
            size_t                 extendedLen = 0;
            uint32_t               base = 0;
            struct td_rebind_table rebinds{};
            int                    buildRc =
                resolved.empty()
                    ? td_keymap_build_mode(defaultStockKeymap_.data(), defaultStockKeymap_.size(), &raw,
                                           &extendedLen, &base, &rebinds, buildMode)
                    : td_keymap_build_user_mode(defaultStockKeymap_.data(), defaultStockKeymap_.size(),
                                                &raw, &extendedLen, &base, &rebinds, keyPtrs.data(),
                                                keyPtrs.size(), buildMode);
            if (buildRc != 0 && !resolved.empty())
                buildRc = td_keymap_build_mode(defaultStockKeymap_.data(), defaultStockKeymap_.size(),
                                               &raw, &extendedLen, &base, &rebinds, buildMode);
            if (buildRc != 0 || raw == nullptr || extendedLen == 0) {
                TD_DEBUG("fd-source: cache keymap build failed variant=" + std::to_string(variant) +
                         " rc=" + std::to_string(buildRc));
                free(raw);
                return false;
            }
            cached.text.assign(raw, extendedLen);
            cached.text.push_back('\0');
            free(raw);
            cached.base = base;
            cached.count = TD_EBPF_UNICODE_COUNT;
            cached.rebinds = rebinds;
            cached.ascii = ascii;
            cached.ready = true;
            return true;
        };
        bool any = false;
        for (int variant = 0; variant < 4; ++variant)
            any = buildVariant(variant) || any;
        if (!any) {
            TD_DEBUG("fd-source: cache keymap build produced no variants");
            return;
        }
        cacheReady_ = true;
        TD_DEBUG("fd-source: cache ready variants=" + std::to_string(cachedKeymaps_[0].ready) +
                 std::to_string(cachedKeymaps_[1].ready) + std::to_string(cachedKeymaps_[2].ready) +
                 std::to_string(cachedKeymaps_[3].ready));
    }

    void EbpfFdSource::initializeKeymapCache() {
        std::string stock = generateDefaultKeymap();
        TD_DEBUG("fd-source: default keymap size=" + std::to_string(stock.size()));
        if (stock.empty())
            return;
        std::scoped_lock lock(mutex_);
        defaultStockKeymap_ = std::move(stock);
        rebuildKeymapCacheLocked();
    }

} // namespace td
