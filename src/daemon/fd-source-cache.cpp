/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "fd-source.hpp"
#include "fcitx/log.hpp"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <sstream>
#include <sys/mman.h>
#include <unistd.h>

namespace td {

    uint32_t EbpfFdSource::keymapHash(const std::string& text) {
        uint32_t hash = 2166136261U;
        for (const unsigned char c : text) {
            hash ^= c;
            hash *= 16777619U;
        }
        return hash;
    }

    uint64_t EbpfFdSource::procStartTime() {
        return procStartTime(getpid());
    }

    uint64_t EbpfFdSource::procStartTime(pid_t pid) {
        std::ifstream file("/proc/" + std::to_string(pid) + "/stat");
        std::string   line;
        if (!std::getline(file, line))
            return 0;
        const size_t close = line.rfind(')');
        if (close == std::string::npos || close + 2 >= line.size())
            return 0;
        std::istringstream stream(line.substr(close + 2));
        std::string        token;
        for (int i = 0; i < 20; ++i) {
            if (!(stream >> token))
                return 0;
            if (i == 19) {
                char* end                      = nullptr;
                errno                          = 0;
                const unsigned long long value = strtoull(token.c_str(), &end, 10);
                return (errno == 0 && end != token.c_str() && *end == '\0') ? static_cast<uint64_t>(value) : 0;
            }
        }
        return 0;
    }

    void EbpfFdSource::closeMetadataMapLocked() {
        if (metadataMap_ != nullptr) {
            const size_t metadataSize = sizeof(struct td_ebpf_keymap_cache_header) + sizeof(struct td_ebpf_keymap_cache_entry) * TD_EBPF_KEYMAP_CACHE_MAX_CONNECTIONS;
            (void)munmap(metadataMap_, metadataSize);
            metadataMap_ = nullptr;
        }
        if (metadataFd_ >= 0) {
            close(metadataFd_);
            metadataFd_ = -1;
        }
    }

    void EbpfFdSource::closeAppConfigMapLocked() {
        if (appConfigMap_ != nullptr) {
            const size_t size = sizeof(struct td_ebpf_app_config_header) + sizeof(struct td_ebpf_app_config_entry) * TD_EBPF_APP_CONFIG_MAX;
            (void)munmap(appConfigMap_, size);
            appConfigMap_ = nullptr;
        }
        if (appConfigFd_ >= 0) {
            close(appConfigFd_);
            appConfigFd_ = -1;
        }
    }

    void EbpfFdSource::writeAppConfigShmLocked() {
        char path[128];
        if (td_ebpf_app_config_path(path, sizeof(path)) <= 0)
            return;
        const size_t metadataSize = sizeof(struct td_ebpf_app_config_header) + sizeof(struct td_ebpf_app_config_entry) * TD_EBPF_APP_CONFIG_MAX;
        if (appConfigMap_ == nullptr) {
            appConfigFd_ = open(path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
            if (appConfigFd_ < 0)
                return;
            if (ftruncate(appConfigFd_, (off_t)metadataSize) != 0) {
                close(appConfigFd_);
                appConfigFd_ = -1;
                return;
            }
            appConfigMap_ = mmap(nullptr, metadataSize, PROT_READ | PROT_WRITE, MAP_SHARED, appConfigFd_, 0);
            if (appConfigMap_ == MAP_FAILED) {
                appConfigMap_ = nullptr;
                close(appConfigFd_);
                appConfigFd_ = -1;
                return;
            }
        }
        auto* header = static_cast<struct td_ebpf_app_config_header*>(appConfigMap_);
        auto* entries = reinterpret_cast<struct td_ebpf_app_config_entry*>(header + 1);
        uint32_t generation = __atomic_load_n(&header->generation, __ATOMIC_RELAXED);
        const uint32_t odd = generation | 1U;
        __atomic_store_n(&header->generation, odd, __ATOMIC_RELEASE);
        struct td_ebpf_app_config_header next{};
        next.magic = TD_EBPF_APP_CONFIG_MAGIC;
        next.version = TD_EBPF_APP_CONFIG_VERSION;
        next.size = static_cast<uint32_t>(metadataSize);
        next.session_id = td_ebpf_session_id();
        next.daemon_start_time = procStartTime();
        next.daemon_pid = static_cast<int32_t>(getpid());
        next.generation = odd;
        std::memset(entries, 0, sizeof(entries[0]) * TD_EBPF_APP_CONFIG_MAX);
        uint32_t count = 0;
        for (const auto& [key, connection] : keymapConnectionsByPid_) {
            if (count >= TD_EBPF_APP_CONFIG_MAX)
                break;
            if (connection.objectId == 0U)
                continue;
            const int32_t clientPid = static_cast<int32_t>(key >> 32U);
            uint64_t clientInode = connection.clientInode;
            if (clientInode == 0U) {
                for (const auto& [candidateInode, candidate] : keymapConnections_) {
                    if (candidate.objectId != connection.objectId)
                        continue;
                    clientInode = candidateInode;
                    break;
                }
            }
            uint32_t mode = static_cast<uint32_t>(keymapDefault_);
            uint32_t variant = TD_EBPF_KEYMAP_VARIANT_HYBRID;
            if (!connection.appId.empty()) {
                if (const auto appIt = keymapApps_.find(connection.appId); appIt != keymapApps_.end())
                    mode = appIt->second;
                if (mode == 2U)
                    variant = TD_EBPF_KEYMAP_VARIANT_COMPOSE;
                else if (keymapLayout_ == 1U)
                    variant = TD_EBPF_KEYMAP_VARIANT_HYBRID;
                else
                    variant = mode == 1U ? TD_EBPF_KEYMAP_VARIANT_REBIND : TD_EBPF_KEYMAP_VARIANT_EXTENDED;
            } else if (keymapDefault_ == 2U) {
                mode = 2U;
                variant = TD_EBPF_KEYMAP_VARIANT_COMPOSE;
            } else {
                mode = 1U;
                variant = TD_EBPF_KEYMAP_VARIANT_HYBRID;
            }
            entries[count].client_inode = clientInode;
            entries[count].client_pid = clientPid;
            entries[count].keymap_mode = mode;
            entries[count].keymap_layout = keymapLayout_;
            entries[count].keymap_variant = variant;
            const size_t n = std::min<size_t>(connection.appId.size(), TD_EBPF_APP_CONFIG_APP_LEN - 1U);
            std::memcpy(entries[count].app_id, connection.appId.data(), n);
            entries[count].app_id[n] = '\0';
            ++count;
        }
        next.count = count;
        std::memcpy(header, &next, sizeof(next));
        __atomic_thread_fence(__ATOMIC_RELEASE);
        __atomic_store_n(&header->generation, odd + 1U, __ATOMIC_RELEASE);
    }

    void EbpfFdSource::writeKeymapCacheFileLocked() {
        char path[128];
        if (td_ebpf_keymap_cache_path(path, sizeof(path)) <= 0) {
            TD_DEBUG("fd-source: cache path generation failed");
            return;
        }
        TD_DEBUG(std::string("fd-source: cache path=") + path);
        if (!cacheReady_ || defaultStockKeymap_.empty())
            return;
        auto writeAll = [](int fd, const void* data, size_t length) {
            const auto* bytes = static_cast<const char*>(data);
            while (length > 0) {
                const ssize_t n = write(fd, bytes, length);
                if (n <= 0)
                    return false;
                bytes += n; // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
                length -= static_cast<size_t>(n);
            }
            return true;
        };
        static const char* const suffixes[4] = {".hybrid.xkb", ".rebind.xkb", ".extended.xkb", ".compose.xkb"};
        for (int mode = 0; mode < 4; ++mode) {
            auto& cached = cachedKeymaps_[mode];
            if (!cached.ready || cached.text.empty())
                continue;
            cached.hash = keymapHash(cached.text);
            if (cached.hash == cached.lastWrittenHash)
                continue;
            char filePath[192];
            (void)snprintf(filePath, sizeof(filePath), "%s%s", path, suffixes[mode]);
            char tempPath[224];
            (void)snprintf(tempPath, sizeof(tempPath), "%s.tmp.%d", filePath, static_cast<int>(getpid()));
            (void)unlink(tempPath);
            const int fd = open(tempPath, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
            if (fd < 0) {
                TD_DEBUG(std::string("fd-source: cache open failed errno=") + std::to_string(errno));
                return;
            }
            const bool ok = writeAll(fd, cached.text.data(), cached.text.size());
            close(fd);
            if (!ok || rename(tempPath, filePath) != 0) {
                TD_DEBUG(std::string("fd-source: cache write/rename failed errno=") + std::to_string(errno));
                (void)unlink(tempPath);
                return;
            }
            cached.lastWrittenHash = cached.hash;
        }
        const size_t metadataSize = sizeof(struct td_ebpf_keymap_cache_header) + sizeof(struct td_ebpf_keymap_cache_entry) * TD_EBPF_KEYMAP_CACHE_MAX_CONNECTIONS;
        if (metadataMap_ == nullptr) {
            metadataFd_ = open(path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
            if (metadataFd_ < 0) {
                TD_DEBUG(std::string("fd-source: cache metadata open failed errno=") + std::to_string(errno));
                return;
            }
            if (ftruncate(metadataFd_, (off_t)metadataSize) != 0) {
                TD_DEBUG(std::string("fd-source: cache ftruncate failed errno=") + std::to_string(errno));
                close(metadataFd_);
                metadataFd_ = -1;
                return;
            }
            metadataMap_ = mmap(nullptr, metadataSize, PROT_READ | PROT_WRITE, MAP_SHARED, metadataFd_, 0);
            if (metadataMap_ == MAP_FAILED) {
                metadataMap_ = nullptr;
                close(metadataFd_);
                metadataFd_ = -1;
                return;
            }
        }
        auto*          header     = static_cast<struct td_ebpf_keymap_cache_header*>(metadataMap_);
        auto*          entries    = reinterpret_cast<struct td_ebpf_keymap_cache_entry*>(header + 1);
        uint32_t       generation = __atomic_load_n(&header->generation, __ATOMIC_RELAXED);
        const uint32_t odd        = generation | 1U;
        __atomic_store_n(&header->generation, odd, __ATOMIC_RELEASE);
        struct td_ebpf_keymap_cache_header next{};
        next.magic             = TD_EBPF_KEYMAP_CACHE_MAGIC;
        next.version           = TD_EBPF_KEYMAP_CACHE_VERSION;
        next.stock_hash        = defaultStockHash_;
        next.stock_size        = static_cast<uint32_t>(defaultStockKeymap_.size());
        next.policy_generation = policyGeneration_;
        next.daemon_pid        = static_cast<int32_t>(getpid());
        next.daemon_start_time = procStartTime();
        next.session_id        = td_ebpf_session_id();
        next.generation        = odd;
        if (cachedKeymaps_[0].ready) {
            next.hybrid_size = static_cast<uint32_t>(cachedKeymaps_[0].text.size());
            next.hybrid_hash = cachedKeymaps_[0].hash;
            next.hybrid_base = cachedKeymaps_[0].base;
            next.hybrid_count = cachedKeymaps_[0].count;
        }
        if (cachedKeymaps_[1].ready) {
            next.rebind_size = static_cast<uint32_t>(cachedKeymaps_[1].text.size());
            next.rebind_hash = cachedKeymaps_[1].hash;
            next.rebind_base = cachedKeymaps_[1].base;
            next.rebind_count = cachedKeymaps_[1].count;
        }
        if (cachedKeymaps_[2].ready) {
            next.extended_size = static_cast<uint32_t>(cachedKeymaps_[2].text.size());
            next.extended_hash = cachedKeymaps_[2].hash;
            next.base          = cachedKeymaps_[2].base;
            next.count         = cachedKeymaps_[2].count;
        }
        if (cachedKeymaps_[3].ready) {
            next.compose_size = static_cast<uint32_t>(cachedKeymaps_[3].text.size());
            next.compose_hash = cachedKeymaps_[3].hash;
            next.compose_base = cachedKeymaps_[3].base;
            next.compose_count = cachedKeymaps_[3].count;
        }
        uint32_t connectionCount = 0;
        std::memset(entries, 0, sizeof(entries[0]) * TD_EBPF_KEYMAP_CACHE_MAX_CONNECTIONS);
        for (const auto& [key, connection] : keymapConnectionsByPid_) {
            if (connectionCount >= TD_EBPF_KEYMAP_CACHE_MAX_CONNECTIONS)
                break;
            if (connection.objectId == 0U)
                continue;
            const int32_t clientPid = static_cast<int32_t>(key >> 32U);
            uint64_t      startTime = connection.clientStartTime;
            if (startTime == 0U)
                startTime = procStartTime(static_cast<pid_t>(clientPid));
            uint64_t clientInode = connection.clientInode;
            if (clientInode == 0U) {
                for (const auto& [candidateInode, candidate] : keymapConnections_) {
                    if (candidate.objectId != connection.objectId)
                        continue;
                    if (candidate.clientStartTime != 0U && startTime != 0U && candidate.clientStartTime != startTime)
                        continue;
                    clientInode = candidateInode;
                    break;
                }
            }
            uint32_t mode = static_cast<uint32_t>(keymapDefault_);
            uint32_t variant = TD_EBPF_KEYMAP_VARIANT_HYBRID;
            if (!connection.appId.empty()) {
                if (const auto appIt = keymapApps_.find(connection.appId); appIt != keymapApps_.end())
                    mode = appIt->second;
                if (mode == 2U)
                    variant = TD_EBPF_KEYMAP_VARIANT_COMPOSE;
                else if (keymapLayout_ == 1U)
                    variant = TD_EBPF_KEYMAP_VARIANT_HYBRID;
                else
                    variant = mode == 1U ? TD_EBPF_KEYMAP_VARIANT_REBIND : TD_EBPF_KEYMAP_VARIANT_EXTENDED;
            } else if (keymapDefault_ == 2U) {
                mode = 2U;
                variant = TD_EBPF_KEYMAP_VARIANT_COMPOSE;
            } else {
                mode = 1U;
                variant = TD_EBPF_KEYMAP_VARIANT_HYBRID;
            }
            entries[connectionCount].client_inode      = clientInode;
            entries[connectionCount].client_pid        = clientPid;
            entries[connectionCount].client_start_time = startTime;
            entries[connectionCount].object_id         = connection.objectId;
            entries[connectionCount].format            = connection.format;
            entries[connectionCount].size              = connection.size;
            entries[connectionCount].keymap_mode       = mode;
            entries[connectionCount].keymap_variant    = variant;
            ++connectionCount;
        }
        next.connection_count = connectionCount;
        std::memcpy(header, &next, sizeof(next));
        __atomic_thread_fence(__ATOMIC_RELEASE);
        __atomic_store_n(&header->generation, odd + 1U, __ATOMIC_RELEASE);
        writeAppConfigShmLocked();
    }

} // namespace td
