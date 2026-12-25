/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "fd-source.hpp"
#include "ebpf/fd-protocol.h"
#include "ebpf/keymap-c.h"
#include "keymap.hpp"
#include "ebpf/unicode-table.h"
#include "wayland-observer.hpp"
#include "fcitx/log.hpp"
#include <cstdio>
#include <dirent.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <thread>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <fcntl.h>
#include <fstream>
#include <memory>
#include <sys/mman.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <vector>
#include <unordered_set>

namespace td {
    namespace {

        constexpr size_t kMaxTargets = 1024U;

        // A Wayland/X11 connection is identified by its socket inode.  A long
        // lived process can open and close many display sockets; the PID alone
        // is therefore not enough to tell whether an entry in targets_ is
        // still live.  Check /proc/<pid>/fd before giving up a slot.
        bool inodeOpenInProcess(int32_t pid, uint64_t inode) {
            if (pid <= 0 || inode == 0U)
                return false;
            char path[64];
            (void)snprintf(path, sizeof(path), "/proc/%d/fd", pid);
            DIR* dir = opendir(path);
            if (dir == nullptr)
                return false;
            char expected[64];
            (void)snprintf(expected, sizeof(expected), "socket:[%llu]", static_cast<unsigned long long>(inode));
            bool found = false;
            char link[64];
            while (struct dirent* entry = readdir(dir)) {
                if (entry->d_name[0] == '.')
                    continue;
                const ssize_t n = readlinkat(dirfd(dir), entry->d_name, link, sizeof(link) - 1);
                if (n <= 0)
                    continue;
                link[n] = '\0';
                if (std::strcmp(link, expected) == 0) {
                    found = true;
                    break;
                }
            }
            closedir(dir);
            return found;
        }

        // Sends the extended keymap back to the shim that asked for it, on the
        // connection the request arrived on.
        void replyKeymap(int conn, uint64_t inode, uint32_t reserved, uint32_t policy_generation, uint32_t base, uint32_t count, uint32_t keymap_object_id, uint32_t keymap_format,
                         uint32_t keymap_size, const uint32_t* object_ids, size_t object_count, int fd) {
            struct td_ebpf_fd_message reply{};
            reply.version           = TD_EBPF_FD_VERSION;
            reply.family            = TD_EBPF_FAMILY_KEYMAP;
            reply.pid               = static_cast<int32_t>(getpid());
            reply.inode             = inode;
            reply.reserved          = reserved;
            reply.policy_generation = policy_generation;
            reply.base              = base;
            reply.count             = count;
            reply.keymap_object_id  = keymap_object_id;
            reply.keymap_format     = keymap_format;
            reply.keymap_size       = keymap_size;
            if (object_count > 8U)
                object_count = 8U;
            reply.keymap_object_count = static_cast<uint32_t>(object_count);
            for (size_t i = 0; i < object_count; ++i)
                reply.keymap_object_ids[i] = object_ids[i];
            struct iovec  iov{.iov_base = &reply, .iov_len = sizeof(reply)};
            struct msghdr header{};
            header.msg_iov    = &iov;
            header.msg_iovlen = 1;
            std::array<char, CMSG_SPACE(sizeof(int))> control{};
            header.msg_control    = control.data();
            header.msg_controllen = control.size();
            struct cmsghdr* cmsg  = CMSG_FIRSTHDR(&header);
            cmsg->cmsg_level      = SOL_SOCKET;
            cmsg->cmsg_type       = SCM_RIGHTS;
            cmsg->cmsg_len        = CMSG_LEN(sizeof(int));
            std::memcpy(CMSG_DATA(cmsg), &fd, sizeof(int));
            (void)sendmsg(conn, &header, MSG_NOSIGNAL | MSG_DONTWAIT);
        }

        void acknowledgeMessage(int conn, const td_ebpf_fd_message& request) {
            if (request.family == TD_EBPF_FAMILY_KEYMAP || request.reserved != TD_EBPF_FD_ACK_FLAG)
                return;
            struct td_ebpf_fd_message reply{};
            reply.version = TD_EBPF_FD_VERSION;
            reply.family  = TD_EBPF_FAMILY_ACK;
            reply.pid     = static_cast<int32_t>(getpid());
            reply.inode   = request.inode;
            (void)send(conn, &reply, sizeof(reply), MSG_NOSIGNAL | MSG_DONTWAIT);
        }

    } // namespace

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
        if (active) {
            std::scoped_lock lock(mutex_);
            if (cacheReady_)
                writeKeymapCacheFileLocked();
        }
    }

    void EbpfFdSource::setSocketRegistrar(SocketRegistrar registrar, SocketUnregistrar unregistrar) {
        std::scoped_lock lock(mutex_);
        registrar_   = std::move(registrar);
        unregistrar_ = std::move(unregistrar);
    }

    void EbpfFdSource::setRebindPolicy(int preset, const std::vector<std::string>& keys) {
        std::scoped_lock lock(mutex_);
        if (rebindPreset_ == preset && userRebindKeys_ == keys)
            return;
        rebindPreset_   = preset;
        userRebindKeys_ = keys;
        ++policyGeneration_;
        // Already-extended clients keep their old table until they re-request;
        // dropping the recorded base makes the next keymap event re-extend.
        keymapBase_.clear();
        keymapModes_.clear();
        pendingKeymaps_.clear();
        rebindTables_.clear();
        rebuildKeymapCacheLocked();
    }

    void EbpfFdSource::setKeymapPolicy(uint32_t defaultMode, const std::vector<std::pair<std::string, uint8_t>>& apps, uint32_t layout) {
        std::scoped_lock lock(mutex_);
        std::unordered_map<std::string, uint8_t> nextApps;
        for (const auto& [app, mode] : apps)
            if (!app.empty())
                nextApps[app] = mode;
        if (keymapDefault_ == defaultMode && keymapLayout_ == layout && keymapApps_ == nextApps)
            return;
        keymapDefault_ = defaultMode;
        keymapLayout_  = layout;
        keymapApps_    = std::move(nextApps);
        ++policyGeneration_;
        keymapBase_.clear();
        keymapModes_.clear();
        pendingKeymaps_.clear();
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
            return keymapDefault_ == 2U ? TD_EBPF_KEYMAP_VARIANT_COMPOSE : TD_EBPF_KEYMAP_VARIANT_HYBRID;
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
    static std::vector<std::string> resolveRebindKeys(int preset, const std::vector<std::string>& custom, const std::string& text) {
        if (preset == 3)
            return custom;
        struct Candidate {
            std::string name;
            uint32_t    evdev = 0;
            bool        media = false;
            bool        fkey  = false;
            bool        safe  = false;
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
                size_t       name_end   = name_begin;
                while (name_end < line_end && text[name_end] != '>')
                    ++name_end;
                if (name_end < line_end && text[name_end] == '>') {
                    const std::string name(text.substr(name_begin, name_end - name_begin));
                    uint32_t          evdev = 0;
                    const size_t      eq    = text.find('=', name_end);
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
                        const bool fkey  = name.compare(0, 2, "FK") == 0;
                        candidates.push_back({.name = name, .evdev = evdev, .media = media, .fkey = fkey,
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
                const bool match = family == 1 ? candidate.media : (family == 2 ? candidate.fkey : (candidate.media || candidate.fkey));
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

    void EbpfFdSource::updateKeymapConnection(uint64_t clientInode, uint32_t objectId, uint32_t format, uint32_t size, std::string_view appId) {
        if (clientInode == 0U || objectId == 0U)
            return;
        std::scoped_lock lock(mutex_);
        auto& connection = keymapConnections_[clientInode];
        if (!appId.empty())
            connection.appId.assign(appId);
        // Keep the first wl_keyboard object on a connection as the primary
        // focus/injection target.  Firefox/GTK create auxiliary keyboard
        // objects later (object 26 after object 15); the auxiliary objects
        // still go into keymapConnectionsByPid_ for the keymap cache, but
        // must not redirect focus/injection away from the primary object.
        if (connection.objectId == 0U)
            connection.objectId = objectId;
        connection.clientInode = clientInode;
        if (format != 0U)
            connection.format = format;
        if (size != 0U)
            connection.size = size;
        const auto target = targets_.find(clientInode);
        if (target != targets_.end() && target->second.pid > 0)
            connection.clientStartTime = procStartTime(target->second.pid);
        while (keymapConnections_.size() > TD_EBPF_KEYMAP_CACHE_MAX_CONNECTIONS) {
            auto victim = keymapConnections_.begin();
            if (victim->first == clientInode)
                ++victim;
            if (victim == keymapConnections_.end())
                break;
            keymapConnections_.erase(victim);
        }
    }

    bool EbpfFdSource::keymapObjectForClientPid(int32_t clientPid, uint32_t& objectId, uint32_t& format, uint32_t& size) {
        if (clientPid <= 0)
            return false;
        std::scoped_lock lock(mutex_);
        uint32_t         found = 0;
        KeymapConnection match;
        for (const auto& [key, connection] : keymapConnectionsByPid_) {
            if (static_cast<int32_t>(key >> 32U) != clientPid || connection.objectId == 0U)
                continue;
            if (found != 0U && found != connection.objectId)
                return false;
            found = connection.objectId;
            match = connection;
        }
        if (found == 0U)
            return false;
        objectId = found;
        format   = match.format;
        size     = match.size;
        return true;
    }

    void EbpfFdSource::updateKeymapAppId(uint64_t clientInode, std::string_view appId) {
        if (clientInode == 0U || appId.empty())
            return;
        std::scoped_lock lock(mutex_);
        bool             changed = false;
        int32_t          pid     = 0;
        if (const auto target = targets_.find(clientInode); target != targets_.end())
            pid = target->second.pid;
        for (auto& [inode, connection] : keymapConnections_) {
            if (inode != clientInode)
                continue;
            if (connection.appId != appId) {
                connection.appId.assign(appId);
                changed = true;
            }
        }
        if (pid > 0) {
            for (auto& [key, connection] : keymapConnectionsByPid_) {
                if (static_cast<int32_t>(key >> 32U) != pid)
                    continue;
                if (connection.appId != appId) {
                    connection.appId.assign(appId);
                    changed = true;
                }
            }
        }
        if (changed && cacheReady_)
            writeKeymapCacheFileLocked();
    }

    void EbpfFdSource::updateKeymapConnectionPid(int32_t clientPid, uint32_t objectId, uint32_t format, uint32_t size, std::string_view appId, uint64_t clientInode) {
        if (clientPid <= 0 || objectId == 0U)
            return;
        std::scoped_lock lock(mutex_);
        const uint64_t key        = (static_cast<uint64_t>(static_cast<uint32_t>(clientPid)) << 32U) | objectId;
        const uint64_t startTime  = procStartTime(clientPid);
        const auto     existing   = keymapConnectionsByPid_.find(key);
        const bool     exists     = existing != keymapConnectionsByPid_.end();
        const bool     changed    = !exists || existing->second.objectId != objectId || existing->second.clientStartTime != startTime ||
                                 (!appId.empty() && existing->second.appId != appId) ||
                                 (clientInode != 0U && existing->second.clientInode != clientInode);
        auto&          connection = keymapConnectionsByPid_[key];
        if (changed) {
            connection.objectId        = objectId;
            connection.clientStartTime = startTime;
            if (!appId.empty())
                connection.appId.assign(appId);
            if (clientInode != 0U)
                connection.clientInode = clientInode;
            if (format != 0U)
                connection.format = format;
            if (size != 0U)
                connection.size = size;
        }
        while (keymapConnectionsByPid_.size() > TD_EBPF_KEYMAP_CACHE_MAX_CONNECTIONS) {
            auto victim = keymapConnectionsByPid_.begin();
            if (victim->first == key)
                ++victim;
            if (victim == keymapConnectionsByPid_.end())
                break;
            keymapConnectionsByPid_.erase(victim);
        }
        if (cacheReady_ && changed)
            writeKeymapCacheFileLocked();
    }

    bool EbpfFdSource::keymapObjectForClientInode(uint64_t clientInode, uint32_t& objectId, uint32_t& format, uint32_t& size) {
        std::scoped_lock lock(mutex_);
        const auto       it = keymapConnections_.find(clientInode);
        if (it == keymapConnections_.end() || it->second.objectId == 0U)
            return false;
        objectId = it->second.objectId;
        format   = it->second.format;
        size     = it->second.size;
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
        const std::vector<std::string> resolved = resolveRebindKeys(rebindPreset_, userRebindKeys_, defaultStockKeymap_);
        std::vector<const char*>       keyPtrs;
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
                cached.base  = 0;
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
            char*                     raw         = nullptr;
            size_t                    extendedLen = 0;
            uint32_t                  base        = 0;
            struct td_rebind_table rebinds{};
            int buildRc = resolved.empty() ?
                td_keymap_build_mode(defaultStockKeymap_.data(), defaultStockKeymap_.size(), &raw, &extendedLen, &base, &rebinds, buildMode) :
                td_keymap_build_user_mode(defaultStockKeymap_.data(), defaultStockKeymap_.size(), &raw, &extendedLen, &base, &rebinds, keyPtrs.data(), keyPtrs.size(), buildMode);
            if (buildRc != 0 && !resolved.empty())
                buildRc = td_keymap_build_mode(defaultStockKeymap_.data(), defaultStockKeymap_.size(), &raw, &extendedLen, &base, &rebinds, buildMode);
            if (buildRc != 0 || raw == nullptr || extendedLen == 0) {
                TD_DEBUG("fd-source: cache keymap build failed variant=" + std::to_string(variant) + " rc=" + std::to_string(buildRc));
                free(raw);
                return false;
            }
            cached.text.assign(raw, extendedLen);
            cached.text.push_back('\0');
            free(raw);
            cached.base    = base;
            cached.count   = TD_EBPF_UNICODE_COUNT;
            cached.rebinds = rebinds;
            cached.ascii   = ascii;
            cached.ready   = true;
            return true;
        };
        bool any = false;
        for (int variant = 0; variant < 4; ++variant)
            any = buildVariant(variant) || any;
        if (!any) {
            TD_DEBUG("fd-source: cache keymap build produced no variants");
            return;
        }
        cachedPolicyGeneration_ = policyGeneration_;
        cacheReady_             = true;
        TD_DEBUG("fd-source: cache ready variants=" + std::to_string(cachedKeymaps_[0].ready) + std::to_string(cachedKeymaps_[1].ready) + std::to_string(cachedKeymaps_[2].ready) + std::to_string(cachedKeymaps_[3].ready));
        writeKeymapCacheFileLocked();
    }

    void EbpfFdSource::initializeKeymapCache() {
        std::string stock = generateDefaultKeymap();
        TD_DEBUG("fd-source: default keymap size=" + std::to_string(stock.size()));
        if (stock.empty())
            return;
        std::scoped_lock lock(mutex_);
        defaultStockKeymap_ = std::move(stock);
        defaultStockHash_   = keymapHash(defaultStockKeymap_);
        rebuildKeymapCacheLocked();
    }

    void EbpfFdSource::handle(int conn, FdGuard receivedFd, const struct td_ebpf_fd_message& payload, int32_t peerPid) {
        TD_DEBUG("fd-source: message family=" + std::to_string(payload.family) + " inode=" + std::to_string(payload.inode) + " pid=" + std::to_string(payload.pid));
        if (payload.version != TD_EBPF_FD_VERSION || payload.pid != peerPid)
            return;

        if (payload.family == TD_EBPF_FAMILY_KEYMAP) {
            {
                std::scoped_lock lock(mutex_);
                if (!targets_.contains(payload.inode)) {
                    TD_DEBUG("fd-source: KEYMAP ignored, inode not tracked inode=" + std::to_string(payload.inode));
                    return;
                }
            }
            // Xwayland is a Wayland client whose X11 keycodes are 8-bit: an
            // extended keymap must never reach it.
            {
                const std::string commPath = "/proc/" + std::to_string(payload.pid) + "/comm";
                std::ifstream     commFile(commPath);
                std::string       comm;
                if (commFile && std::getline(commFile, comm) && (comm == "Xwayland" || comm == "fcitx5"))
                    return;
            }
            // The shim forwards the compositor's keymap descriptor; the addon
            // extends it and sends the result back over the same connection.
            const int keymapFd = receivedFd.release();
            TD_DEBUG("fd-source: KEYMAP inode=" + std::to_string(payload.inode) + " fd=" + std::to_string(keymapFd));
            if (keymapFd < 0) {
                // Confirmation that the shim actually swapped the extended
                // keymap into the application's wl_keyboard.keymap event.
                // Only promote keymapBase_ after this confirmation; a bare
                // socket replay after a daemon restart must not be mistaken
                // for keymap recovery.
                if (payload.count == TD_EBPF_UNICODE_COUNT) {
                    std::scoped_lock lock(mutex_);
                    const auto       pending      = pendingKeymaps_.find(payload.inode);
                    const bool       pendingMatch = pending != pendingKeymaps_.end() && pending->second.base == payload.base && pending->second.stockHash == payload.reserved &&
                        pending->second.policyGeneration == payload.policy_generation && asciiTables_.contains(payload.inode) && rebindTables_.contains(payload.inode);
                    if (pendingMatch) {
                        keymapBase_[payload.inode] = payload.base;
                        keymapModes_[payload.inode] = pending->second.mode;
                        pendingKeymaps_.erase(pending);
                    } else if (cacheReady_ && payload.reserved == defaultStockHash_ && payload.policy_generation == cachedPolicyGeneration_) {
                        // The shim used one of the daemon's prebuilt cache
                        // variants (nonblocking Wayland client).  Match the
                        // base/count to identify which mode it installed.
                        for (int variant = 0; variant < 4; ++variant) {
                            const auto& cached = cachedKeymaps_[variant];
                            if (!cached.ready || payload.reserved2 != static_cast<uint32_t>(variant) ||
                                payload.base != cached.base || payload.count != cached.count)
                                continue;
                            keymapBase_[payload.inode]   = cached.base;
                            keymapModes_[payload.inode]  = variant == TD_EBPF_KEYMAP_VARIANT_EXTENDED ? 0U
                                                           : variant == TD_EBPF_KEYMAP_VARIANT_COMPOSE ? 2U
                                                                                                     : 1U;
                            asciiTables_[payload.inode]  = cached.ascii;
                            rebindTables_[payload.inode] = cached.rebinds;
                            pendingKeymaps_.erase(payload.inode);
                            break;
                        }
                    }
                }
                return;
            }
            FdGuard guard(keymapFd);
            // A new keymap event replaces the application's keymap.  Drop any
            // previous routing/rebind state before validation so a failed
            // build cannot leave the daemon injecting against the old tables.
            {
                std::scoped_lock lock(mutex_);
                keymapBase_.erase(payload.inode);
                keymapModes_.erase(payload.inode);
                pendingKeymaps_.erase(payload.inode);
                asciiTables_.erase(payload.inode);
                rebindTables_.erase(payload.inode);
            }
            struct stat status{};
            if (fstat(guard.get(), &status) != 0 || status.st_size <= 0)
                return;
            const auto size = static_cast<size_t>(status.st_size);
            if (size > 1048576U)
                return;
            std::string text(size, '\0');
            if (pread(guard.get(), text.data(), size, 0) != static_cast<ssize_t>(size) || !text.starts_with("xkb_keymap"))
                return;
            if (const char* dumpPath = ::getenv("TRONGDONG_EBPF_DUMP_KEYMAP"); dumpPath != nullptr && dumpPath[0] != '\0') {
                std::FILE* dump = std::fopen(dumpPath, "w");
                if (dump != nullptr) {
                    std::fwrite(text.data(), 1, text.size(), dump);
                    (void)std::fclose(dump);
                }
            }
            const uint8_t mode    = keymapModeForInode(payload.inode);
            const uint8_t variant = keymapVariantForInode(payload.inode);
            char*         raw         = nullptr;
            size_t        extendedLen = 0;
            uint32_t      base        = 0;
            struct td_rebind_table rebinds{};
            std::string   extendedStorage;
            if (variant == TD_EBPF_KEYMAP_VARIANT_COMPOSE) {
                extendedStorage = composeKeymap().text;
                if (extendedStorage.empty()) {
                    TD_DEBUG("fd-source: compose keymap unavailable");
                    return;
                }
                extendedStorage.push_back('\0');
                base = 0;
            } else {
                std::vector<std::string> resolved;
                {
                    std::scoped_lock lock(mutex_);
                    resolved = resolveRebindKeys(rebindPreset_, userRebindKeys_, text);
                }
                std::vector<const char*> keyPtrs;
                for (const auto& key : resolved)
                    keyPtrs.push_back(key.c_str());
                int buildMode = TD_KEYMAP_MODE_HYBRID;
                if (variant == TD_EBPF_KEYMAP_VARIANT_REBIND)
                    buildMode = TD_KEYMAP_MODE_REBIND;
                else if (variant == TD_EBPF_KEYMAP_VARIANT_EXTENDED)
                    buildMode = TD_KEYMAP_MODE_EXTENDED;
                /* The user's sacrifice list first; a list that does not compile
                 * falls back to the automatic selection so typing keeps working. */
                int buildRc = resolved.empty() ? td_keymap_build_mode(text.data(), text.size(), &raw, &extendedLen, &base, &rebinds, buildMode) :
                                                 td_keymap_build_user_mode(text.data(), text.size(), &raw, &extendedLen, &base, &rebinds, keyPtrs.data(), keyPtrs.size(), buildMode);
                if (buildRc != 0 && !resolved.empty())
                    buildRc = td_keymap_build_mode(text.data(), text.size(), &raw, &extendedLen, &base, &rebinds, buildMode);
                if (buildRc != 0) {
                    TD_DEBUG("fd-source: KEYMAP build failed rc=" + std::to_string(buildRc));
                    return;
                }
                if (raw == nullptr || extendedLen == 0)
                    return;
                extendedStorage.assign(raw, extendedLen);
                extendedStorage.push_back('\0');
                free(raw);
            }
            std::string extendedText = std::move(extendedStorage);
            if (const char* extDumpPath = ::getenv("TRONGDONG_EBPF_DUMP_EXTENDED"); extDumpPath != nullptr && extDumpPath[0] != '\0') {
                std::FILE* dump = std::fopen(extDumpPath, "w");
                if (dump != nullptr) {
                    std::fwrite(extendedText.data(), 1, extendedText.size(), dump);
                    (void)std::fclose(dump);
                }
            }
            // Never hand the client a keymap that does not compile.
            if (validateKeymap(text) && !validateKeymap(extendedText))
                return;
            const int memory = static_cast<int>(syscall(SYS_memfd_create, "trongdong-keymap", MFD_CLOEXEC));
            if (memory < 0)
                return;
            if (ftruncate(memory, static_cast<off_t>(extendedText.size())) != 0 || pwrite(memory, extendedText.data(), extendedText.size(), 0) != static_cast<ssize_t>(extendedText.size())) {
                close(memory);
                return;
            }
            uint32_t policyGeneration = 0;
            {
                std::scoped_lock lock(mutex_);
                policyGeneration = policyGeneration_;
                keymapBase_.erase(payload.inode);
                pendingKeymaps_[payload.inode] = PendingKeymap{.base = base, .stockHash = payload.reserved, .policyGeneration = policyGeneration, .mode = mode};
                td_ascii_table ascii{};
                if (td_keymap_ascii_build(text.data(), text.size(), &ascii) == 0) {
                    asciiTables_[payload.inode] = ascii;
                }
                rebindTables_[payload.inode] = rebinds;
            }
            uint32_t keymapObjectId = 0;
            uint32_t keymapFormat   = 0;
            uint32_t keymapSize     = 0;
            for (int attempt = 0; attempt < 10; ++attempt) {
                if (keymapObjectForClientInode(payload.inode, keymapObjectId, keymapFormat, keymapSize))
                    break;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (keymapObjectId == 0U)
                (void)keymapObjectForClientPid(payload.pid, keymapObjectId, keymapFormat, keymapSize);
            uint32_t objectIds[8] = {0};
            size_t   objectCount  = 0;
            {
                std::scoped_lock lock(mutex_);
                auto addObject = [&](uint32_t id) {
                    if (id == 0U)
                        return;
                    for (size_t i = 0; i < objectCount; ++i)
                        if (objectIds[i] == id)
                            return;
                    if (objectCount < 8U)
                        objectIds[objectCount++] = id;
                };
                addObject(keymapObjectId);
                for (const auto& [key, connection] : keymapConnectionsByPid_) {
                    if (static_cast<int32_t>(key >> 32U) == payload.pid)
                        addObject(connection.objectId);
                }
                for (const auto& [inode, connection] : keymapConnections_) {
                    if (inode == payload.inode)
                        addObject(connection.objectId);
                }
            }
            if (objectCount == 0U && keymapObjectId != 0U)
                objectIds[objectCount++] = keymapObjectId;
            replyKeymap(conn, payload.inode, payload.reserved, policyGeneration, base, TD_EBPF_UNICODE_COUNT, keymapObjectId, keymapFormat, keymapSize,
                        objectIds, objectCount, memory);
            close(memory);
            return;
        }
        if (payload.family == TD_EBPF_FAMILY_TRACK) {
            // Pre-connect report: track the client inode/tgid early so the
            // client-side keyboard uprobe is gated in before the first
            // wl_seat.get_keyboard request.  Validate the transferred FD so a
            // same-uid peer cannot inject an arbitrary inode into the BPF maps.
            const int received = receivedFd.release();
            if (received < 0)
                return;
            FdGuard   guard(received);
            int       type       = 0;
            socklen_t typeLength = sizeof(type);
            if (getsockopt(guard.get(), SOL_SOCKET, SO_TYPE, &type, &typeLength) != 0 || type != SOCK_STREAM)
                return;
            struct stat status{};
            if (fstat(guard.get(), &status) != 0 || static_cast<uint64_t>(status.st_ino) != payload.inode)
                return;
            EbpfWaylandObserver::instance().trackClientInode(payload.inode, payload.pid);
            acknowledgeMessage(conn, payload);
            return;
        }
        if (payload.family != TD_EBPF_FAMILY_WAYLAND && payload.family != TD_EBPF_FAMILY_X11 && payload.family != 0)
            return;
        // A socket the shim inherited (WAYLAND_SOCKET, DISPLAY fd) arrives with
        // family 0: the shim never saw a connect() to classify. Resolve the
        // family from the observer's UNIX_DIAG connection table; unknown means
        // the connection is not established yet, so the fd is dropped and the
        // shim replays it on its next message.
        uint32_t family = payload.family;
        if (family == 0)
            family = EbpfWaylandObserver::instance().familyForInode(payload.inode);

        const int received = receivedFd.release();
        if (received < 0)
            return;
        FdGuard   guard(received);

        int       type       = 0;
        socklen_t typeLength = sizeof(type);
        if (getsockopt(guard.get(), SOL_SOCKET, SO_TYPE, &type, &typeLength) != 0 || type != SOCK_STREAM)
            return;
        struct stat status{};
        if (fstat(guard.get(), &status) != 0 || static_cast<uint64_t>(status.st_ino) != payload.inode)
            return;
        struct ucred peer{};
        socklen_t    peerLength = sizeof(peer);
        if (getsockopt(guard.get(), SOL_SOCKET, SO_PEERCRED, &peer, &peerLength) == 0 && peerLength == sizeof(peer) && peer.pid > 0)
            EbpfWaylandObserver::instance().noteServerPid(peer.pid, family == TD_EBPF_FAMILY_X11);
        EbpfWaylandObserver::instance().noteClientSocket(payload.inode, payload.pid, family == TD_EBPF_FAMILY_X11);
        uint64_t  cookie    = 0;
        socklen_t cookieLen = sizeof(cookie);
        if (getsockopt(guard.get(), SOL_SOCKET, SO_COOKIE, &cookie, &cookieLen) != 0 || cookieLen != sizeof(cookie) || cookie == 0U) {
            TD_DEBUG("fd-source: WAYLAND SO_COOKIE failed inode=" + std::to_string(payload.inode) + " errno=" + std::to_string(errno));
            return;
        }
        SocketRegistrar registrar;
        {
            std::scoped_lock lock(mutex_);
            registrar = registrar_;
        }
        if (registrar && !registrar(guard.get(), cookie)) {
            TD_DEBUG("fd-source: WAYLAND registerSocket failed inode=" + std::to_string(payload.inode) + " cookie=" + std::to_string(cookie));
            return;
        }
        EbpfWaylandObserver::instance().trackClientInode(payload.inode, payload.pid);
        // The SOCKHASH map now owns the kernel socket reference.  The
        // received FD is closed by FdGuard when this function returns.
        SocketUnregistrar unregistrar;
        uint64_t          evictedInode  = 0;
        uint64_t          evictedCookie = 0;
        {
            std::scoped_lock lock(mutex_);
            unregistrar = unregistrar_;
            // Bound the table.  Prefer a target whose socket fd has already
            // been closed by its process: otherwise stale sockets from long
            // lived apps fill the table and evict the application the user
            // actually focuses.  Only fall back to LRU when every entry is
            // still open.
            if (targets_.size() >= kMaxTargets && !targets_.contains(payload.inode)) {
                auto oldest = targets_.end();
                for (auto it = targets_.begin(); it != targets_.end(); ++it) {
                    if (!inodeOpenInProcess(it->second.pid, it->first)) {
                        oldest = it;
                        break;
                    }
                    if (oldest == targets_.end() || it->second.lastUsed < oldest->second.lastUsed)
                        oldest = it;
                }
                if (oldest != targets_.end()) {
                    evictedInode  = oldest->first;
                    evictedCookie = oldest->second.cookie;
                    keymapBase_.erase(oldest->first);
                    pendingKeymaps_.erase(oldest->first);
                    asciiTables_.erase(oldest->first);
                    rebindTables_.erase(oldest->first);
                    keymapConnections_.erase(oldest->first);
                    targets_.erase(oldest);
                }
            }
            targets_[payload.inode] = Entry{.pid = payload.pid, .family = family, .cookie = cookie, .lastUsed = ++clock_};
        }
        if (unregistrar && evictedCookie != 0U)
            unregistrar(evictedCookie);
        if (evictedInode != 0U)
            EbpfWaylandObserver::instance().untrackClientInode(evictedInode);
        acknowledgeMessage(conn, payload);
    }

} // namespace td
