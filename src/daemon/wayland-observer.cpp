/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "wayland-observer.hpp"
#include "fcitx/log.hpp"
#include "object-path.h"
#include "fd-acquire.hpp"
#include "fd-source.hpp"
#include "unix-diag.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>
#include <bpf/bpf.h>
#include <bpf/libbpf.h>
#include <linux/bpf.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <linux/sock_diag.h>
#include <linux/unix_diag.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <unistd.h>
#include <xcb/xcb.h>

namespace td {
    namespace {
        // The observer walks raw protocol bytes, so offsets are pointer
        // arithmetic on buffers whose bounds were just checked.
        // NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic)

        bool numeric(const char* text) {
            if ((text == nullptr) || ((*text) == 0))
                return false;
            for (const auto* p = text; (*p) != 0; ++p)
                if (*p < '0' || *p > '9')
                    return false;
            return true;
        }

        struct Descriptor {
            pid_t pid = 0;
            int   fd  = -1;
        };

        using OwnerTable = std::unordered_map<uint64_t, std::vector<Descriptor>>;

        uint64_t socketInode(const std::string& name) {
            constexpr std::string_view kPrefix = "socket:[";
            if (!name.starts_with(kPrefix) || name.back() != ']')
                return 0;
            const std::string digits = name.substr(kPrefix.size(), name.size() - kPrefix.size() - 1);
            if (digits.empty())
                return 0;
            char* end                      = nullptr;
            errno                          = 0;
            const unsigned long long inode = std::strtoull(digits.c_str(), &end, 10);
            if (errno != 0 || end != digits.c_str() + digits.size())
                return 0;
            return inode;
        }

        uint64_t nowNs() {
            return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                             std::chrono::steady_clock::now().time_since_epoch())
                                             .count());
        }

        struct StatTimer {
            std::atomic<uint64_t>& target;
            bool                   enabled;
            uint64_t               start = enabled ? nowNs() : 0;
            ~StatTimer() {
                if (enabled)
                    target.fetch_add(nowNs() - start, std::memory_order_relaxed);
            }
        };

        // NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic,clang-diagnostic-sign-compare,cppcoreguidelines-narrowing-conversions)
        void scanPidOwners(pid_t pid, OwnerTable& owners) {
            if (pid <= 0)
                return;
            const auto proc = std::filesystem::path("/proc") / std::to_string(pid);
            struct stat procStat{};
            if (stat(proc.c_str(), &procStat) != 0)
                return;
            // /proc/<pid>/fd read permissions determine which sockets are visible.
            // Do not discard Xorg merely because its UID differs from fcitx5.
            const auto      fds = proc / "fd";
            std::error_code ec;
            for (std::filesystem::directory_iterator it(fds, std::filesystem::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
                const auto fdStr = it->path().filename().string();
                if (!numeric(fdStr.c_str()))
                    continue;
                const auto link = std::filesystem::read_symlink(it->path(), ec);
                if (ec) {
                    ec.clear();
                    continue;
                }
                const uint64_t ino = socketInode(link.string());
                if (ino != 0U)
                    owners[ino].push_back({.pid = pid, .fd = static_cast<int>(std::strtol(fdStr.c_str(), nullptr, 10))});
            }
        }

        OwnerTable listSocketOwners() {
            OwnerTable owners;
            for (const auto& entry : std::filesystem::directory_iterator("/proc", std::filesystem::directory_options::skip_permission_denied)) {
                const auto name = entry.path().filename().string();
                if (!numeric(name.c_str()))
                    continue;
                const auto pid = static_cast<pid_t>(std::strtol(name.c_str(), nullptr, 10));
                scanPidOwners(pid, owners);
            }
            return owners;
        }

        // Targeted scan for the periodic refresh: client-side descriptors
        // come from the fd source's inode->pid map, so the periodic scan only
        // needs the known display-server pids.  A full /proc walk is still
        // used for the slower reconciliation pass and for connect verification.
        OwnerTable listSocketOwnersForPids(const std::vector<pid_t>& pids) {
            OwnerTable owners;
            std::vector<pid_t> sorted = pids;
            std::sort(sorted.begin(), sorted.end());
            sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());
            for (const pid_t pid : sorted)
                scanPidOwners(pid, owners);
            return owners;
        }

        using UnixEntry = unixdiag::Entry;

        // Matches struct display_path in wire-observer.bpf.c.
        struct DisplayPath {
            uint32_t len = 0;
            char     path[108]{};
        };

        std::unordered_map<uint64_t, UnixEntry> unixPeers(bool* completeOut = nullptr) {
            std::unordered_map<uint64_t, UnixEntry> result;
            if (completeOut != nullptr)
                *completeOut = false;
            const int fd = socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC, NETLINK_SOCK_DIAG);
            if (fd < 0)
                return result;
            struct Request {
                nlmsghdr      nl;
                unix_diag_req req;
            } req{};
            req.nl.nlmsg_len     = sizeof(req);
            req.nl.nlmsg_type    = SOCK_DIAG_BY_FAMILY;
            req.nl.nlmsg_flags   = NLM_F_REQUEST | NLM_F_DUMP;
            req.nl.nlmsg_seq     = 1;
            req.req.sdiag_family = AF_UNIX;
            req.req.udiag_states = ~0U;
            req.req.udiag_show   = UDIAG_SHOW_PEER | UDIAG_SHOW_NAME;
            sockaddr_nl kernel{};
            kernel.nl_family = AF_NETLINK;
            if (connect(fd, reinterpret_cast<sockaddr*>(&kernel), sizeof(kernel)) != 0 || send(fd, &req, sizeof(req), 0) != static_cast<ssize_t>(sizeof(req))) {
                close(fd);
                return result;
            }
            unixdiag::ParseState    state;
            std::array<char, 65536> buffer{};
            while (!state.stop) {
                const ssize_t n = recv(fd, buffer.data(), buffer.size(), MSG_TRUNC);
                if (n <= 0)
                    break;
                if (static_cast<size_t>(n) > buffer.size())
                    break; // truncated datagram: the dump is incomplete
                if (!unixdiag::parseDatagram(buffer.data(), static_cast<size_t>(n), result, state))
                    break;
            }
            close(fd);
            if (completeOut != nullptr)
                *completeOut = state.complete && !state.interrupted;
            return result;
        }

        // NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic,clang-diagnostic-sign-compare,cppcoreguidelines-narrowing-conversions)
        std::string displaySocketName() {
            const char* name = std::getenv("WAYLAND_DISPLAY");
            if ((name == nullptr) || ((*name) == 0))
                return {};
            if (name[0] == '/')
                return name;
            const char* runtime = std::getenv("XDG_RUNTIME_DIR");
            if ((runtime == nullptr) || ((*runtime) == 0))
                return {};
            return std::string(runtime) + "/" + name;
        }

        std::string x11SocketName() {
            const char* display = std::getenv("DISPLAY");
            if ((display == nullptr) || ((*display) == 0))
                return {};
            const std::string value(display);
            const size_t      colon = value.rfind(':');
            if (colon == std::string::npos)
                return {};
            size_t i = colon + 1;
            while (i < value.size() && value[i] >= '0' && value[i] <= '9')
                ++i;
            if (i == colon + 1 || (i != value.size() && value[i] != '.'))
                return {};
            return "/tmp/.X11-unix/X" + value.substr(colon + 1, i - colon - 1);
        }

        pid_t serverPidFor(std::string name) {
            if (name.empty())
                return 0;
            const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
            if (fd < 0)
                return 0;
            sockaddr_un addr{};
            addr.sun_family = AF_UNIX;
            bool abstract   = false;
            if (name[0] == '@') {
                abstract = true;
                name[0]  = '\0';
            }
            if (name.size() >= sizeof(addr.sun_path)) {
                close(fd);
                return 0;
            }
            std::memcpy(addr.sun_path, name.data(), name.size());
            if (!abstract)
                addr.sun_path[name.size()] = '\0'; // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index)
            const auto len = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + name.size() + (abstract ? 0 : 1));
            if (connect(fd, reinterpret_cast<sockaddr*>(&addr), len) != 0) {
                close(fd);
                return 0;
            }
            ucred      creds{};
            socklen_t  length = sizeof(creds);
            const bool ok     = getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &creds, &length) == 0;
            close(fd);
            return ok && creds.pid > 0 ? creds.pid : 0;
        }

        // SO_PEERCRED of the X11 socket names the process that created the
        // listening socket, which can be a wrapper (kwin_wayland_wrapper) that
        // hands the fd to the real server. Prefer another holder of the same
        // listening socket when one exists.
        pid_t x11ServerPid() {
            const std::string path = x11SocketName();
            if (path.empty())
                return 0;
            const pid_t peer        = serverPidFor(path) != 0 ? serverPidFor(path) : serverPidFor("@" + path);
            const auto  diag        = unixPeers();
            uint64_t    listenInode = 0;
            for (const auto& [ino, entry] : diag) {
                if (entry.name == path || entry.name == ("@" + path)) {
                    listenInode = ino;
                    break;
                }
            }
            if (listenInode == 0)
                return peer;
            const auto      owners = listSocketOwners();
            std::set<pid_t> candidates;
            for (const auto& [ino, descriptors] : owners)
                if (ino == listenInode)
                    for (const auto& descriptor : descriptors)
                        candidates.insert(descriptor.pid);
            if (candidates.empty())
                return peer;
            for (const pid_t pid : candidates)
                if (pid != peer)
                    return pid;
            return peer;
        }

        // SO_PEERCRED of the Wayland socket names the process that created the
        // listening socket, which can be a wrapper (kwin_wayland_wrapper) that
        // hands the fd to the real compositor.  Return every visible holder of
        // that listening socket plus the peer pid so the caller can watch the
        // whole process tree.
        std::set<pid_t> waylandServerPids() {
            std::set<pid_t>   pids;
            const std::string path = displaySocketName();
            if (path.empty())
                return pids;
            const pid_t peer = serverPidFor(path) != 0 ? serverPidFor(path) : serverPidFor("@" + path);
            if (peer > 0)
                pids.insert(peer);
            const auto diag        = unixPeers();
            uint64_t   listenInode = 0;
            for (const auto& [ino, entry] : diag) {
                if (entry.name == path || entry.name == ("@" + path)) {
                    listenInode = ino;
                    break;
                }
            }
            if (listenInode == 0)
                return pids;
            const auto owners = listSocketOwners();
            const auto it     = owners.find(listenInode);
            if (it != owners.end())
                for (const auto& descriptor : it->second)
                    pids.insert(descriptor.pid);
            return pids;
        }

        uint32_t load32(const unsigned char* ptr) {
            uint32_t value = 0;
            std::memcpy(&value, ptr, sizeof(value));
            return value;
        }

        // NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    } // namespace

    EbpfWaylandObserver& EbpfWaylandObserver::instance() {
        // Never destroyed: the singletons are constructed in dependency order
        // (keyboard -> observer -> fd-source) and would otherwise be destroyed
        // in reverse while the keyboard's shutdown() still calls into them.
        static EbpfWaylandObserver* observer = new EbpfWaylandObserver();
        return *observer;
    }

    EbpfWaylandObserver::EbpfWaylandObserver() : statsEnabled_([] {
        const char* env = std::getenv("TRONGDONG_EBPF_STATS");
        return env != nullptr && env[0] != '\0';
    }()) {
        for (auto& counter : statRecordsByKind_)
            counter.store(0, std::memory_order_relaxed);
    }

    EbpfWaylandObserver::~EbpfWaylandObserver() {
        stop();
    }

    ObserverStats EbpfWaylandObserver::stats() const {
        ObserverStats result;
        result.refreshWakesRequested  = statRefreshWakesRequested_.load(std::memory_order_relaxed);
        result.refreshWakesDeadline   = statRefreshWakesDeadline_.load(std::memory_order_relaxed);
        result.refreshRuns            = statRefreshRuns_.load(std::memory_order_relaxed);
        result.refreshRetries         = statRefreshRetries_.load(std::memory_order_relaxed);
        result.refreshFullScans       = statRefreshFullScans_.load(std::memory_order_relaxed);
        result.refreshTargetedScans   = statRefreshTargetedScans_.load(std::memory_order_relaxed);
        result.refreshListOwnersCalls = statRefreshListOwnersCalls_.load(std::memory_order_relaxed);
        result.refreshListOwnersNs    = statRefreshListOwnersNs_.load(std::memory_order_relaxed);
        result.refreshDiagCalls       = statRefreshDiagCalls_.load(std::memory_order_relaxed);
        result.refreshDiagNs          = statRefreshDiagNs_.load(std::memory_order_relaxed);
        result.refreshTotalNs         = statRefreshTotalNs_.load(std::memory_order_relaxed);
        result.pollCalls              = statPollCalls_.load(std::memory_order_relaxed);
        result.pollWithRecords        = statPollWithRecords_.load(std::memory_order_relaxed);
        result.pollTimeouts           = statPollTimeouts_.load(std::memory_order_relaxed);
        result.pollErrors             = statPollErrors_.load(std::memory_order_relaxed);
        result.records                = statRecords_.load(std::memory_order_relaxed);
        for (size_t i = 0; i < result.recordsByKind.size(); ++i)
            result.recordsByKind[i] = statRecordsByKind_[i].load(std::memory_order_relaxed);
        result.callbackNs        = statCallbackNs_.load(std::memory_order_relaxed);
        result.parseNs           = statParseNs_.load(std::memory_order_relaxed);
        result.lostDrainCalls    = statLostDrainCalls_.load(std::memory_order_relaxed);
        result.lostDrainEmpty    = statLostDrainEmpty_.load(std::memory_order_relaxed);
        result.lostDrainWithLoss = statLostDrainWithLoss_.load(std::memory_order_relaxed);
        result.lostDrainEmptyNs  = statLostDrainEmptyNs_.load(std::memory_order_relaxed);
        result.lostDrainLossNs   = statLostDrainLossNs_.load(std::memory_order_relaxed);
        result.lostDrainSkipped  = statLostDrainSkipped_.load(std::memory_order_relaxed);
        result.lostMapScans      = statLostMapScans_.load(std::memory_order_relaxed);
        return result;
    }

    int EbpfWaylandObserver::initialize() {
        const bool hasWayland = !displaySocketName().empty();
        x11Server_            = x11ServerPid();
        // A nested test session can pin the compositor explicitly: the uprobe
        // is system-wide, so another compositor on the machine would otherwise
        // claim the first event.
        if (const char* pinned = std::getenv("TRONGDONG_EBPF_COMPOSITOR_PID"); pinned != nullptr && *pinned != 0)
            compositor_ = static_cast<pid_t>(std::strtol(pinned, nullptr, 10));
        if (!hasWayland && (x11Server_ == 0))
            return -ENOTCONN;

        const char* objectPath = std::getenv("TRONGDONG_EBPF_OBJECT_PATH");
        if (objectPath == nullptr || objectPath[0] == '\0')
            objectPath = TD_EBPF_OBJECT_PATH;
        object_ = bpf_object__open_file(objectPath, nullptr);
        if ((object_ == nullptr) || (libbpf_get_error(object_) != 0)) {
            object_ = nullptr;
            return -ENOENT;
        }
        if (bpf_object__load(object_) != 0)
            return -errno;
        // Raw tracepoints: the regular tracepoint attach reads the event id from
        // tracefs, which is root-only, so it fails with EACCES for a non-root
        // fcitx5 even with CAP_PERFMON. Raw tracepoints go through
        // BPF_RAW_TRACEPOINT_OPEN and never touch tracefs.
        const std::array<std::array<const char*, 2>, 4> tpNames{
            {
                {"td_sys_enter", "sys_enter"},
                {"td_sys_exit", "sys_exit"},
                {"td_client_write_enter", "sys_enter"},
                {"td_client_write_exit", "sys_exit"},
            },
        };
        for (const auto& item : tpNames) {
            bpf_program* prog = bpf_object__find_program_by_name(object_, item[0]);
            if (prog == nullptr)
                return -ENOENT;
            bpf_link* link = bpf_program__attach_raw_tracepoint(prog, item[1]);
            if ((link == nullptr) || (libbpf_get_error(link) != 0)) {
                const long code = libbpf_get_error(link);
                return code != 0 ? static_cast<int>(code) : -errno;
            }
            links_.push_back(link);
        }
        if (hasWayland) {
            // The compositor pid is learned from SO_PEERCRED on the client
            // socket reported by the fd source.  No libwayland uprobe or private
            // struct layout is required.
        }
        watcherFd_         = bpf_object__find_map_fd_by_name(object_, "watched_tgids");
        lostFd_            = bpf_object__find_map_fd_by_name(object_, "lost_by_inode");
        lostReasonsFd_     = bpf_object__find_map_fd_by_name(object_, "lost_reasons");
        lostEventsFd_      = bpf_object__find_map_fd_by_name(object_, "lost_events");
        sentBytesFd_       = bpf_object__find_map_fd_by_name(object_, "server_sent_bytes");
        readBytesFd_       = bpf_object__find_map_fd_by_name(object_, "client_read_bytes");
        trackedInodesFd_   = bpf_object__find_map_fd_by_name(object_, "tracked_client_inodes");
        trackedTgidsFd_    = bpf_object__find_map_fd_by_name(object_, "tracked_client_tgids");
        trackedServersFd_  = bpf_object__find_map_fd_by_name(object_, "tracked_server_inodes");
        clientCaptureFd_   = bpf_object__find_map_fd_by_name(object_, "client_request_inodes");
        displayPathsFd_    = bpf_object__find_map_fd_by_name(object_, "display_paths");
        if (displayPathsFd_ >= 0) {
            // The BPF connect() hook matches the client's sun_path against
            // these paths so a new client is tracked from its very first
            // request (wl_seat.get_keyboard included).
            const std::array<std::string, 2> paths{displaySocketName(), x11SocketName()};
            for (uint32_t i = 0; i < paths.size(); ++i) {
                DisplayPath value{};
                const std::string& path = paths[i];
                if (!path.empty() && path.size() <= sizeof(value.path)) {
                    value.len = static_cast<uint32_t>(path.size());
                    std::memcpy(value.path, path.data(), path.size());
                }
                (void)bpf_map_update_elem(displayPathsFd_, &i, &value, BPF_ANY);
            }
        }
        const int events = bpf_object__find_map_fd_by_name(object_, "observations");
        if (watcherFd_ < 0 || lostFd_ < 0 || lostReasonsFd_ < 0 || events < 0 || clientCaptureFd_ < 0)
            return -ENOENT;
        if (watcherFd_ >= 0) {
            for (const pid_t pid : {compositor_, x11Server_}) {
                if (pid > 0)
                    watchDescendants(pid);
            }
            if (hasWayland) {
                for (const pid_t pid : waylandServerPids()) {
                    if (compositor_ == 0)
                        compositor_ = pid;
                    watchDescendants(pid);
                }
            }
        }
        ring_ = ring_buffer__new(events, &EbpfWaylandObserver::ringCallback, this, nullptr);
        if (ring_ == nullptr)
            return -ENOMEM;
        if (lostEventsFd_ >= 0) {
            // Map the single generation counter before runtime restrictions.
            // Old objects without a mappable array still use the lookup.
            void* mapped = mmap(nullptr, sizeof(uint64_t), PROT_READ, MAP_SHARED, lostEventsFd_, 0);
            if (mapped != MAP_FAILED)
                lostEventsMapped_ = static_cast<const uint64_t*>(mapped);
        }
        return 0;
    }

    int EbpfWaylandObserver::prepare() {
        std::scoped_lock lock(mutex_);
        if (object_ != nullptr)
            return 0;
        const int error = initialize();
        if (error != 0) {
            if (ring_ != nullptr) {
                ring_buffer__free(ring_);
                ring_ = nullptr;
            }
            for (auto* link : links_)
                bpf_link__destroy(link);
            links_.clear();
            if (object_ != nullptr) {
                bpf_object__close(object_);
                object_ = nullptr;
            }
            return error;
        }
        return 0;
    }

    int EbpfWaylandObserver::start() {
        std::scoped_lock lock(mutex_);
        if (worker_.joinable())
            return 0;
        if (ring_ == nullptr)
            return -ENOTCONN;
        refreshCount_.store(0, std::memory_order_release);
        stop_.store(false, std::memory_order_release);
        {
            std::scoped_lock refreshLock(refreshMutex_);
            refreshRequested_ = false;
        }
        refreshRetryPending_ = false;
        refreshRetries_      = 0;
        nextFullScan_        = {};
        worker_              = std::thread(&EbpfWaylandObserver::run, this);
        refreshThread_       = std::thread(&EbpfWaylandObserver::refreshLoop, this);
        return 0;
    }

    uint32_t EbpfWaylandObserver::familyForInode(uint64_t inode) {
        std::scoped_lock lock(mutex_);
        const auto       it = connections_.find(inode);
        if (it == connections_.end())
            return 0;
        return it->second.isX11 ? TD_EBPF_FAMILY_X11 : TD_EBPF_FAMILY_WAYLAND;
    }

    uint64_t EbpfWaylandObserver::focusGeneration(FocusGenerationCounts* counts) {
        std::scoped_lock lock(mutex_);
        if (counts)
            *counts = focusCounts_;
        return focusGeneration_;
    }

    uint64_t EbpfWaylandObserver::bumpFocusLocked(uint64_t FocusGenerationCounts::*reason) {
        ++(focusCounts_.*reason);
        return ++focusGeneration_;
    }

    void EbpfWaylandObserver::setExcludedPid(pid_t pid) {
        excludedPid_.store(pid, std::memory_order_release);
    }

    void EbpfWaylandObserver::watchPid(pid_t pid) {
        if (pid <= 0 || watcherFd_ < 0)
            return;
        const __u32 key = static_cast<__u32>(pid);
        const __u8  one = 1;
        (void)bpf_map_update_elem(watcherFd_, &key, &one, BPF_ANY);
    }

    void EbpfWaylandObserver::watchDescendants(pid_t root) {
        if (root <= 0)
            return;
        std::set<pid_t>    seen;
        std::vector<pid_t> queue{root};
        while (!queue.empty() && seen.size() < 256U) {
            const pid_t pid = queue.back();
            queue.pop_back();
            if (pid <= 0 || !seen.insert(pid).second)
                continue;
            watchPid(pid);
            std::ifstream children("/proc/" + std::to_string(pid) + "/task/" + std::to_string(pid) + "/children");
            pid_t         child = 0;
            while (children >> child) {
                if (child > 0 && !seen.contains(child))
                    queue.push_back(child);
            }
        }
    }

    void EbpfWaylandObserver::noteServerPid(pid_t pid, bool isX11) {
        if (pid <= 0)
            return;
        std::scoped_lock lock(mutex_);
        if (isX11)
            x11Server_ = pid;
        else if (compositor_ == 0)
            compositor_ = pid;
        // SO_PEERCRED names the process that created the listening socket.
        // On KDE that is kwin_wayland_wrapper, while the actual compositor is
        // its child kwin_wayland.  Watch the whole descendant tree so the
        // kernel sees the real server's sends.
        watchDescendants(pid);
        TD_DEBUG("observer: server pid=" + std::to_string(pid) + " x11=" + std::to_string(isX11 ? 1 : 0));
        requestRefresh();
    }

    void EbpfWaylandObserver::noteClientSocket(uint64_t clientInode, int32_t pid, bool isX11) {
        if (clientInode == 0U)
            return;
        uint32_t objectId = 0U, format = 0U, size = 0U;
        (void)EbpfFdSource::instance().keymapObjectForClientInode(clientInode, objectId, format, size);
        const auto hit = unixdiag::lookupInode(clientInode);
        uint64_t serverInode = hit.entry.peer;
        if (hit.status == unixdiag::LookupStatus::Unavailable) {
            const auto peers = unixPeers();
            const auto peer  = peers.find(clientInode);
            if (peer != peers.end())
                serverInode = peer->second.peer;
        }
        if (serverInode == 0U) {
            requestRefresh();
            return;
        }
        std::scoped_lock lock(mutex_);
        auto&            conn = connections_[serverInode];
        if (conn.clientInode != 0U && conn.clientInode != clientInode)
            return;
        conn.clientInode = clientInode;
        if (pid > 0)
            conn.pid = static_cast<uint32_t>(pid);
        conn.isX11 = isX11;
        if (!conn.isX11 && !conn.boundaryKnown && !boundaryLost_.contains(serverInode)) {
            conn.boundaryKnown = true;
            conn.atBoundary    = true;
        }
        if (objectId != 0U && conn.keyboardObjectId == 0U) {
            conn.keyboardObjectId = objectId;
            conn.keymapFormat     = format;
            conn.keymapSize       = size;
            conn.keymapKnown      = true;
        }
        if (conn.keyboardObjectId != 0U)
            applyPendingWireLocked(serverInode, conn);
        // Replay the bytes that were captured before the connection was
        // identified while still holding the lock: otherwise a chunk arriving
        // on the live path in onBytes() would be parsed before these older
        // bytes and the stream order would be broken.
        if (const auto unknown = unknownBytes_.find(serverInode); unknown != unknownBytes_.end()) {
            replayUnknownBytesLocked(serverInode, conn, unknown->second.tgid, unknown->second.overflow, unknown->second.data);
            unknownBytes_.erase(unknown);
        }
        if (trackedServersFd_ >= 0 && trackedServerInodes_.insert(serverInode).second) {
            const __u64 one = 1;
            (void)bpf_map_update_elem(trackedServersFd_, &serverInode, &one, BPF_ANY);
        }
        if (!baselineSet_.contains(clientInode))
            setBaselineLocked(serverInode, clientInode);
        TD_DEBUG("observer: note client inode=" + std::to_string(clientInode) + " server=" + std::to_string(serverInode) + " pid=" + std::to_string(pid) +
                    " object=" + std::to_string(objectId));
        requestRefresh();
    }

    void EbpfWaylandObserver::setBaselineLocked(uint64_t serverInode, uint64_t clientInode) {
        if (sentBytesFd_ < 0 || readBytesFd_ < 0)
            return;
        uint64_t sent = 0;
        if (bpf_map_lookup_elem(sentBytesFd_, &serverInode, &sent) != 0 && errno != ENOENT)
            return;
        if (bpf_map_update_elem(readBytesFd_, &clientInode, &sent, BPF_ANY) == 0)
            baselineSet_.insert(clientInode);
    }

    void EbpfWaylandObserver::trackClientInode(uint64_t clientInode, int32_t pid) {
        if (clientInode == 0U)
            return;
        {
            std::scoped_lock lock(trackMutex_);
            trackedClientInodes_.insert(clientInode);
            trackedClientLastSeen_[clientInode] = std::chrono::steady_clock::now();
            if (trackedInodesFd_ >= 0) {
                const __u64 one = 1;
                (void)bpf_map_update_elem(trackedInodesFd_, &clientInode, &one, BPF_ANY);
            }
            if (clientCaptureFd_ >= 0) {
                const __u64 one = 1;
                (void)bpf_map_update_elem(clientCaptureFd_, &clientInode, &one, BPF_ANY);
            }
            if (pid > 0) {
                trackedClientPids_[clientInode] = pid;
                if (trackedTgidsFd_ >= 0) {
                    const uint32_t key = static_cast<uint32_t>(pid);
                    const __u64    one = 1;
                    (void)bpf_map_update_elem(trackedTgidsFd_, &key, &one, BPF_ANY);
                }
            }
        }
        {
            std::scoped_lock lock(mutex_);
            for (const auto& [serverInode, conn] : connections_) {
                if (conn.clientInode == clientInode) {
                    if (!baselineSet_.contains(clientInode))
                        setBaselineLocked(serverInode, clientInode);
                    break;
                }
            }
        }
        requestRefresh();
    }

    void EbpfWaylandObserver::untrackClientInode(uint64_t clientInode) {
        if (clientInode == 0U)
            return;
        {
            std::scoped_lock lock(trackMutex_);
            trackedClientInodes_.erase(clientInode);
            trackedClientLastSeen_.erase(clientInode);
            pendingConnects_.erase(clientInode);
            acceptedInodes_.erase(clientInode);
            if (trackedInodesFd_ >= 0)
                (void)bpf_map_delete_elem(trackedInodesFd_, &clientInode);
            if (clientCaptureFd_ >= 0)
                (void)bpf_map_delete_elem(clientCaptureFd_, &clientInode);
            if (readBytesFd_ >= 0)
                (void)bpf_map_delete_elem(readBytesFd_, &clientInode);
            if (lostFd_ >= 0)
                (void)bpf_map_delete_elem(lostFd_, &clientInode);
            if (lostReasonsFd_ >= 0)
                (void)bpf_map_delete_elem(lostReasonsFd_, &clientInode);
            const auto pidIt = trackedClientPids_.find(clientInode);
            if (pidIt != trackedClientPids_.end()) {
                const int32_t pid = pidIt->second;
                trackedClientPids_.erase(pidIt);
                bool stillUsed = false;
                for (const auto& [inode, otherPid] : trackedClientPids_) {
                    (void)inode;
                    if (otherPid == pid) {
                        stillUsed = true;
                        break;
                    }
                }
                if (!stillUsed && trackedTgidsFd_ >= 0) {
                    const uint32_t key = static_cast<uint32_t>(pid);
                    (void)bpf_map_delete_elem(trackedTgidsFd_, &key);
                }
            }
        }
        {
            std::scoped_lock lock(mutex_);
            clientParsers_.erase(clientInode);
            baselineSet_.erase(clientInode);
        }
    }

    void EbpfWaylandObserver::discardConnect(uint64_t clientInode, int32_t pid) {
        if (clientInode == 0U)
            return;
        untrackClientInode(clientInode);
        if (pid > 0 && trackedTgidsFd_ >= 0) {
            bool used = false;
            {
                std::scoped_lock lock(trackMutex_);
                for (const auto& [inode, otherPid] : trackedClientPids_) {
                    (void)inode;
                    if (otherPid == pid) {
                        used = true;
                        break;
                    }
                }
            }
            if (!used) {
                const uint32_t key = static_cast<uint32_t>(pid);
                (void)bpf_map_delete_elem(trackedTgidsFd_, &key);
            }
        }
    }

    bool EbpfWaylandObserver::isExcludedClientPid(int32_t pid) const {
        if (pid <= 0)
            return false;
        return pid == getpid() || pid == excludedPid_.load(std::memory_order_acquire) || pid == x11Server_;
    }

    EbpfWaylandObserver::PeerCheck EbpfWaylandObserver::checkPeer(uint64_t clientInode, bool isX11, const char** reason) {
        const auto setReason = [reason](const char* text) {
            if (reason != nullptr)
                *reason = text;
        };
        const std::string path = isX11 ? x11SocketName() : displaySocketName();
        if (path.empty()) {
            setReason("no display socket in the environment");
            return PeerCheck::Rejected;
        }
        auto client = unixdiag::lookupInode(clientInode);
        auto server = client.entry.peer != 0U ? unixdiag::lookupInode(client.entry.peer) : unixdiag::LookupResult{};
        if (client.status == unixdiag::LookupStatus::Unavailable ||
            (client.entry.peer != 0U && server.status == unixdiag::LookupStatus::Unavailable)) {
            bool       complete = false;
            const auto peers    = unixPeers(&complete);
            if (!complete) {
                setReason("SOCK_DIAG dump incomplete");
                return PeerCheck::Pending;
            }
            const auto lookup = [&peers](uint64_t inode) -> unixdiag::LookupResult {
                const auto it = peers.find(inode);
                if (it == peers.end())
                    return {.status = unixdiag::LookupStatus::Missing, .entry = {}};
                return {.status = unixdiag::LookupStatus::Found, .entry = it->second};
            };
            client = lookup(clientInode);
            server = lookup(client.entry.peer);
        }
        if (client.status == unixdiag::LookupStatus::Missing) {
            setReason("client socket already closed");
            return PeerCheck::Rejected;
        }
        const uint64_t serverInode = client.entry.peer;
        if (serverInode == 0U) {
            setReason("peer not accepted yet");
            return PeerCheck::Pending;
        }
        if (server.status != unixdiag::LookupStatus::Found || server.entry.peer != clientInode) {
            setReason("peer socket missing or changed in SOCK_DIAG");
            return PeerCheck::Pending;
        }
        // The accepted socket inherits the listener's bound name: it must be
        // this display's socket, not some other listener.  unixPeers() reports
        // abstract sockets as "@/path", matching the "@" + path form.
        if (server.entry.name != path && server.entry.name != ("@" + path)) {
            setReason("peer socket is not bound to the display path");
            return PeerCheck::Rejected;
        }
        const auto owners = listSocketOwners();
        // Only the display server that was identified for this session counts
        // as the peer owner: the resolvable X server, or for Wayland the
        // resolved compositor and the accepter the fd worker pinned.  A
        // process that merely holds a socket with the same name is not it.
        std::set<pid_t> serverPids;
        if (isX11) {
            if (x11Server_ > 0)
                serverPids.insert(x11Server_);
        } else {
            if (compositor_ > 0)
                serverPids.insert(compositor_);
            if (const pid_t accepter = fdAcquireServerPid(); accepter > 0)
                serverPids.insert(accepter);
        }
        const auto ownerIt = owners.find(serverInode);
        if (ownerIt != owners.end()) {
            bool otherOwner = false;
            for (const auto& descriptor : ownerIt->second) {
                // The daemon itself holds the accepted descriptor the fd
                // source handed it until the keymap is sent; that reference
                // is not the server's owner.
                if (descriptor.pid == getpid())
                    continue;
                otherOwner = true;
                if (serverPids.contains(descriptor.pid))
                    return PeerCheck::Confirmed;
            }
            if (otherOwner) {
                setReason("peer socket is owned by another process");
                return PeerCheck::Rejected;
            }
        }
        // The compositor is not dumpable (kwin_wayland): /proc cannot show the
        // owner.  The accepted socket inode the fd source read out of the
        // display server's fd table is the ground truth.
        uint64_t accepted = 0;
        {
            std::scoped_lock lock(trackMutex_);
            const auto       it = acceptedInodes_.find(clientInode);
            if (it != acceptedInodes_.end())
                accepted = it->second;
        }
        if (accepted != 0U) {
            if (accepted == serverInode)
                return PeerCheck::Confirmed;
            setReason("peer differs from the display server's accepted socket");
            return PeerCheck::Rejected;
        }
        setReason("display server accepted socket not yet known");
        return PeerCheck::Pending;
    }

    void EbpfWaylandObserver::noteAcceptedInode(uint64_t clientInode, uint64_t acceptedInode) {
        if (clientInode == 0U || acceptedInode == 0U)
            return;
        PendingConnect pending{};
        bool           hasPending = false;
        {
            std::scoped_lock lock(trackMutex_);
            acceptedInodes_[clientInode] = acceptedInode;
            const auto it                = pendingConnects_.find(clientInode);
            if (it != pendingConnects_.end()) {
                hasPending = true;
                pending    = it->second;
            }
        }
        if (hasPending)
            resolveConnect(clientInode, pending.pid, pending.isX11);
    }

    void EbpfWaylandObserver::resolveConnect(uint64_t clientInode, int32_t pid, bool isX11) {
        if (clientInode == 0U)
            return;
        if (isExcludedClientPid(pid)) {
            {
                std::scoped_lock lock(trackMutex_);
                pendingConnects_.erase(clientInode);
            }
            discardConnect(clientInode, pid);
            return;
        }
        const char* reason = nullptr;
        switch (checkPeer(clientInode, isX11, &reason)) {
        case PeerCheck::Confirmed: {
            std::chrono::steady_clock::time_point pendingSince{};
            {
                std::scoped_lock lock(trackMutex_);
                const auto it = pendingConnects_.find(clientInode);
                if (it != pendingConnects_.end()) {
                    if (it->second.pid == pid && it->second.isX11 == isX11)
                        pendingSince = it->second.since;
                    pendingConnects_.erase(it);
                }
            }
            if (pendingSince != std::chrono::steady_clock::time_point{}) {
                TD_DEBUG("observer: fd verified pending_us=" << std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - pendingSince).count());
            }
            trackClientInode(clientInode, pid);
            noteClientSocket(clientInode, pid, isX11);
            TD_DEBUG("observer: client connect inode=" + std::to_string(clientInode) + " pid=" + std::to_string(pid) +
                     " x11=" + std::to_string(isX11 ? 1 : 0));
            return;
        }
        case PeerCheck::Rejected: {
            {
                std::scoped_lock lock(trackMutex_);
                pendingConnects_.erase(clientInode);
            }
            discardConnect(clientInode, pid);
            TD_DEBUG("observer: client connect inode=" + std::to_string(clientInode) + " pid=" + std::to_string(pid) +
                     " rejected (" + (reason != nullptr ? reason : "peer is not the display server") + ")");
            return;
        }
        case PeerCheck::Pending:
            break;
        }
        bool fresh = false;
        {
            std::scoped_lock lock(trackMutex_);
            auto&            entry = pendingConnects_[clientInode];
            entry.pid              = pid;
            entry.isX11            = isX11;
            if (entry.since == std::chrono::steady_clock::time_point{}) {
                entry.since = std::chrono::steady_clock::now();
                fresh       = true;
            }
        }
        if (fresh) {
            // connect() returned but the peer is not verifiable yet (accept()
            // has not run, or the non-dumpable compositor's accepted socket
            // has not been reported by the fd source).  Keep the BPF capture
            // entry alive so wl_seat.get_keyboard is not missed while waiting;
            // verifyPendingConnects() decides once the peer is known.
            trackClientInode(clientInode, pid);
            requestRefresh();
        }
    }

    void EbpfWaylandObserver::verifyPendingConnects() {
        using Clock = std::chrono::steady_clock;
        struct Pending {
            uint64_t               inode;
            PendingConnect         entry;
        };
        std::vector<Pending> list;
        {
            std::scoped_lock lock(trackMutex_);
            list.reserve(pendingConnects_.size());
            for (const auto& [inode, entry] : pendingConnects_)
                list.push_back({inode, entry});
        }
        const auto now = Clock::now();
        for (const auto& item : list) {
            if (now - item.entry.since > std::chrono::seconds(5)) {
                {
                    std::scoped_lock lock(trackMutex_);
                    pendingConnects_.erase(item.inode);
                }
                discardConnect(item.inode, item.entry.pid);
                TD_DEBUG("observer: client connect inode=" + std::to_string(item.inode) + " timed out (peer unverified)");
                continue;
            }
            resolveConnect(item.inode, item.entry.pid, item.entry.isX11);
        }
    }

    bool EbpfWaylandObserver::nativeDrained(uint64_t clientInode, std::string* reason) {
        const auto reject = [reason](std::string text) {
            if (reason != nullptr)
                *reason = std::move(text);
            return false;
        };
        std::scoped_lock lock(mutex_);
        for (const auto& [serverInode, conn] : connections_) {
            if (conn.clientInode != clientInode)
                continue;
            // A lost capture boundary means we cannot prove the compositor's
            // stream is at a message boundary.  Fail closed until a matched
            // keyboard uprobe event resynchronizes the parser; an idle timeout
            // is not proof that a partial message is not still in flight.
            if (!conn.boundaryKnown || !conn.atBoundary) {
                std::string rxhead;
                if (conn.rx.size() >= 8U) {
                    const uint32_t oid = load32(conn.rx.data());
                    const uint32_t word = load32(conn.rx.data() + 4);
                    rxhead = " oid=" + std::to_string(oid) + " sz=" + std::to_string(word >> 16U) + " op=" + std::to_string(word & 0xffffU);
                }
                TD_DEBUG("observer: drain fail boundary inode=" + std::to_string(clientInode) + " boundaryKnown=" + std::to_string(conn.boundaryKnown) + " atBoundary=" + std::to_string(conn.atBoundary) + " rx=" + std::to_string(conn.rx.size()) + " injected=" + std::to_string(conn.injectedBytes) + rxhead);
                return reject(!conn.boundaryKnown ? "unknown message boundary" : "partial Wayland message");
            }
            if (sentBytesFd_ < 0 || readBytesFd_ < 0) {
                const uint64_t now = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
                if (conn.lastBytesNs == 0U || now - conn.lastBytesNs > 2000000ULL)
                    return true;
                return reject("recent compositor traffic");
            }
            uint64_t sent = 0;
            uint64_t read = 0;
            if (bpf_map_lookup_elem(sentBytesFd_, &serverInode, &sent) != 0 && errno != ENOENT)
                return reject(std::string("server counter lookup: ") + std::strerror(errno));
            if (bpf_map_lookup_elem(readBytesFd_, &clientInode, &read) != 0 && errno != ENOENT)
                return reject(std::string("client counter lookup: ") + std::strerror(errno));
            // client_read_bytes counts every byte the client read, including
            // the SOCKMAP-injected bytes.  Require the client to have read all
            // compositor bytes plus all bytes we injected, so the next burst
            // cannot overtake the previous one.
            if (read < sent) {
                TD_DEBUG("observer: drain fail read<sent inode=" + std::to_string(clientInode) + " sent=" + std::to_string(sent) + " read=" + std::to_string(read) + " injected=" + std::to_string(conn.injectedBytes));
                return reject("client behind compositor by " + std::to_string(sent - read) + " bytes");
            }
            if ((read - sent) < conn.injectedBytes) {
                TD_DEBUG("observer: drain fail injected inode=" + std::to_string(clientInode) + " sent=" + std::to_string(sent) + " read=" + std::to_string(read) + " injected=" + std::to_string(conn.injectedBytes));
                return reject("previous output unread: " + std::to_string(conn.injectedBytes - (read - sent)) + " bytes");
            }
            return true;
        }
        return reject("no tracked client connection");
    }

    void EbpfWaylandObserver::noteInjectedBytes(uint64_t clientInode, size_t bytes) {
        if (clientInode == 0U || bytes == 0U)
            return;
        std::scoped_lock lock(mutex_);
        for (auto& [serverInode, conn] : connections_) {
            (void)serverInode;
            if (conn.clientInode == clientInode) {
                conn.injectedBytes += bytes;
                return;
            }
        }
    }

    bool EbpfWaylandObserver::refreshedOnce() {
        return refreshCount_.load(std::memory_order_acquire) != 0;
    }

    void EbpfWaylandObserver::stop() {
        stop_.store(true, std::memory_order_release);
        {
            std::scoped_lock refreshLock(refreshMutex_);
            refreshRequested_ = true;
        }
        refreshCv_.notify_all();
        if (refreshThread_.joinable())
            refreshThread_.join();
        if (worker_.joinable())
            worker_.join();
        std::scoped_lock lock(mutex_);
        focused_ = {};
        if (ring_ != nullptr) {
            ring_buffer__free(ring_);
            ring_ = nullptr;
        }
        for (auto* link : links_)
            bpf_link__destroy(link);
        links_.clear();
        if (lostEventsMapped_ != nullptr) {
            (void)munmap(const_cast<uint64_t*>(lostEventsMapped_), sizeof(uint64_t));
            lostEventsMapped_ = nullptr;
        }
        if (object_ != nullptr) {
            bpf_object__close(object_);
            object_ = nullptr;
        }
        connections_.clear();
        unknownBytes_.clear();
        clientParsers_.clear();
        {
            std::scoped_lock trackLock(trackMutex_);
            trackedClientInodes_.clear();
            trackedClientPids_.clear();
            trackedClientLastSeen_.clear();
            pendingConnects_.clear();
            acceptedInodes_.clear();
        }
        trackedServerInodes_.clear();
        baselineSet_.clear();
        boundaryLost_.clear();
        sentBytesFd_      = -1;
        readBytesFd_      = -1;
        trackedInodesFd_  = -1;
        trackedTgidsFd_   = -1;
        trackedServersFd_ = -1;
        clientCaptureFd_  = -1;
        displayPathsFd_   = -1;
        lostEventsFd_     = -1;
        compositor_       = 0;
        x11Server_        = 0;
        if (statsEnabled_) {
            const auto st = stats();
            TD_INFO("observer stats: refresh_runs=" << st.refreshRuns
                    << " req=" << st.refreshWakesRequested
                    << " deadline=" << st.refreshWakesDeadline
                    << " retries=" << st.refreshRetries
                    << " full=" << st.refreshFullScans
                    << " targeted=" << st.refreshTargetedScans
                    << " owners_calls=" << st.refreshListOwnersCalls
                    << " owners_ms=" << (st.refreshListOwnersNs / 1000000.0)
                    << " diag_calls=" << st.refreshDiagCalls
                    << " diag_ms=" << (st.refreshDiagNs / 1000000.0)
                    << " refresh_ms=" << (st.refreshTotalNs / 1000000.0)
                    << " polls=" << st.pollCalls
                    << " poll_records=" << st.pollWithRecords
                    << " poll_timeouts=" << st.pollTimeouts
                    << " poll_errors=" << st.pollErrors
                    << " records=" << st.records
                    << " kind1=" << st.recordsByKind[1]
                    << " kind3=" << st.recordsByKind[3]
                    << " kind6=" << st.recordsByKind[6]
                    << " kind7=" << st.recordsByKind[7]
                    << " callback_ms=" << (st.callbackNs / 1000000.0)
                    << " parse_ms=" << (st.parseNs / 1000000.0)
                    << " lost_scans=" << st.lostMapScans
                    << " lost_skipped=" << st.lostDrainSkipped
                    << " lost_calls=" << st.lostDrainCalls
                    << " lost_empty=" << st.lostDrainEmpty
                    << " lost_with_loss=" << st.lostDrainWithLoss
                    << " lost_empty_ms=" << (st.lostDrainEmptyNs / 1000000.0)
                    << " lost_loss_ms=" << (st.lostDrainLossNs / 1000000.0));
        }
    }

    bool EbpfWaylandObserver::focused(EbpfWaylandTarget& result) {
        std::scoped_lock lock(mutex_);
        if (!worker_.joinable() || focused_.pid <= 0 || focused_.keyboard == 0)
            return false;
        result = focused_;
        return true;
    }

    bool EbpfWaylandObserver::stillFocused(const EbpfWaylandTarget& expected) {
        std::scoped_lock lock(mutex_);
        return expected.generation == focused_.generation && expected.socketInode == focused_.socketInode && expected.pid == focused_.pid &&
            expected.keyboard == focused_.keyboard && expected.clientInode == focused_.clientInode;
    }

    bool EbpfWaylandObserver::refreshConnections() {
        std::unordered_set<uint64_t>          trackedInodes;
        std::unordered_map<uint64_t, int32_t> trackedPids;
        std::unordered_set<uint64_t>          pendingInodes;
        std::vector<pid_t>                    scanPids;
        bool                                  needFullScan = false;
        {
            std::scoped_lock lock(trackMutex_);
            trackedInodes = trackedClientInodes_;
            trackedPids   = trackedClientPids_;
            pendingInodes.reserve(pendingConnects_.size());
            for (const auto& [inode, entry] : pendingConnects_) {
                (void)entry;
                pendingInodes.insert(inode);
            }
            for (const auto inode : trackedClientInodes_) {
                if (!trackedClientPids_.contains(inode))
                    needFullScan = true;
            }
        }
        // The client-side descriptors come from the fd source's authoritative
        // inode->pid mapping (synthesized below), so the periodic scan only
        // needs the display-server pids to identify server-side owners.
        if (x11Server_ > 0)
            scanPids.push_back(x11Server_);
        if (compositor_ > 0)
            scanPids.push_back(compositor_);
        if (const pid_t accepter = fdAcquireServerPid(); accepter > 0)
            scanPids.push_back(accepter);
        const auto now       = std::chrono::steady_clock::now();
        const bool fullScan  = needFullScan || now >= nextFullScan_;
        if (fullScan)
            nextFullScan_ = now + std::chrono::seconds(5);
        OwnerTable owners;
        {
            StatTimer timer{statRefreshListOwnersNs_, statsEnabled_};
            if (statsEnabled_)
                statRefreshListOwnersCalls_.fetch_add(1, std::memory_order_relaxed);
            owners = fullScan ? listSocketOwners() : listSocketOwnersForPids(scanPids);
        }
        if (statsEnabled_) {
            if (fullScan)
                statRefreshFullScans_.fetch_add(1, std::memory_order_relaxed);
            else
                statRefreshTargetedScans_.fetch_add(1, std::memory_order_relaxed);
        }
        // A non-dumpable client's /proc/<pid>/fd is unreadable, but the fd
        // source already reported its pid.  Keep the tracked inode visible to
        // the connection builder; SOCK_DIAG still proves whether it is alive.
        for (const auto& [inode, pid] : trackedPids) {
            if (pid > 0 && !owners.contains(inode))
                owners[inode].push_back({.pid = pid, .fd = -1});
        }
        bool                                    peersComplete = false;
        std::unordered_map<uint64_t, UnixEntry> peers;
        {
            StatTimer timer{statRefreshDiagNs_, statsEnabled_};
            if (statsEnabled_)
                statRefreshDiagCalls_.fetch_add(1, std::memory_order_relaxed);
            peers = unixPeers(&peersComplete);
        }
        // A client may close its display socket while the process stays
        // alive.  Drop tracked inodes that have been absent from a complete
        // netlink SOCK_DIAG dump for a grace period so the BPF maps do not
        // keep stale entries forever.  The diag dump is not limited by /proc
        // permissions, so a non-dumpable client is still seen as alive, and a
        // partial dump is never used to prove absence.
        if (peersComplete) {
            const auto            now = std::chrono::steady_clock::now();
            std::vector<uint64_t> gone;
            {
                std::scoped_lock lock(trackMutex_);
                for (const auto inode : trackedClientInodes_) {
                    if (peers.contains(inode)) {
                        trackedClientLastSeen_[inode] = now;
                        continue;
                    }
                    auto it = trackedClientLastSeen_.find(inode);
                    if (it == trackedClientLastSeen_.end()) {
                        trackedClientLastSeen_[inode] = now;
                        continue;
                    }
                    if (now - it->second > std::chrono::seconds(2))
                        gone.push_back(inode);
                }
            }
            for (const auto inode : gone)
                untrackClientInode(inode);
        }
        if (owners.empty() || peers.empty())
            return false;
        std::unordered_map<uint64_t, Connection> next;
        for (const auto& [inode, descriptors] : owners) {
            const auto diag = peers.find(inode);
            if (diag == peers.end() || diag->second.peer == 0)
                continue;
            // A connect whose peer is not verified yet keeps capturing bytes
            // (the BPF maps are already armed) but is not a focus target until
            // checkPeer() confirms it.
            if (pendingInodes.contains(inode))
                continue;
            std::set<pid_t> clientPids;
            Descriptor      target{};
            for (const auto& candidate : descriptors) {
                clientPids.insert(candidate.pid);
                target = candidate;
            }
            // Only follow sockets the daemon actually tracks.  The /proc and
            // UNIX_DIAG scans see every socket on the system; feeding all of
            // them into the observer saturates the ring buffer and makes
            // unrelated connections evict focused clients.
            int32_t trackedPid = 0;
            bool    tracked = trackedInodes.contains(inode);
            if (!tracked) {
                const auto pidIt = trackedPids.find(inode);
                if (pidIt != trackedPids.end() && clientPids.contains(pidIt->second))
                    tracked = true;
            }
            if (!tracked)
                continue;
            if (trackedPid == 0 && clientPids.size() != 1)
                trackedPid = EbpfFdSource::instance().pidForInode(inode);
            // Never guess among multiple distinct users of an inherited socket.
            // The fd source records which process actually connected, so a
            // socket shared with children still resolves unambiguously.
            if (clientPids.size() != 1) {
                if (trackedPid <= 0 || !clientPids.contains(trackedPid)) {
                    continue;
                }
                for (const auto& candidate : descriptors)
                    if (candidate.pid == trackedPid)
                        target = candidate;
            }
            // fcitx5 itself is a Wayland client (its UI binds wl_seat and
            // wl_keyboard); its own connection must never be a focus target.
            // After the daemon migration getpid() is the daemon, so the addon
            // pid is supplied explicitly.
            if (target.pid == getpid() || target.pid == excludedPid_.load(std::memory_order_acquire))
                continue;
            // Xwayland is a Wayland client too: its own Wayland connection
            // carries wl_keyboard events but is not an application focus.
            if (target.pid == x11Server_)
                continue;
            // The owned socket is the application's end; the peer is the
            // server's end, which may belong to a non-dumpable process and
            // therefore not appear in owners at all. Key the connection by the
            // peer, because that is the inode the server's sends carry.
            Connection connection{};
            connection.pid         = static_cast<uint32_t>(target.pid);
            connection.clientInode = inode;
            {
                uint32_t objectId = 0, format = 0, size = 0;
                if (EbpfFdSource::instance().keymapObjectForClientInode(inode, objectId, format, size) && objectId != 0U) {
                    connection.keyboardObjectId = objectId;
                    connection.keymapFormat     = format;
                    connection.keymapSize       = size;
                    connection.keymapKnown      = true;
                }
            }
            // The X11 server is dumpable (Xorg/Xwayland), so its accepted
            // sockets are in owners; a Wayland connection's server side
            // (kwin_wayland) is not readable and stays Wayland.
            const auto serverOwner = owners.find(diag->second.peer);
            if (serverOwner != owners.end()) {
                for (const auto& descriptor : serverOwner->second)
                    if (descriptor.pid == x11Server_)
                        connection.isX11 = true;
            }
            next[diag->second.peer] = std::move(connection);
        }
        // A proxy or wrapper may be the process actually writing to the
        // server side of a tracked connection.  Watch every visible owner of
        // those server inodes in addition to the compositor process tree.
        for (const auto& [serverInode, conn] : next) {
            (void)conn;
            const auto ownerIt = owners.find(serverInode);
            if (ownerIt != owners.end())
                for (const auto& descriptor : ownerIt->second)
                    watchPid(descriptor.pid);
        }
        TD_DEBUG("observer: refresh owners=" + std::to_string(owners.size()) + " peers=" + std::to_string(peers.size()) + " connections=" + std::to_string(next.size()));
        {
            std::scoped_lock lock(mutex_);
            for (auto& [ino, conn] : next) {
                if (boundaryLost_.contains(ino)) {
                    conn.boundaryKnown = false;
                    conn.atBoundary    = false;
                }
            }
            for (auto& [ino, conn] : next) {
                auto it = connections_.find(ino);
                if (it != connections_.end() && it->second.clientInode == conn.clientInode && it->second.pid == conn.pid) {
                    if (conn.promoteToScannedX11(it->second)) {
                        if (focused_.socketInode == ino) {
                            focused_ = {};
                            bumpFocusLocked(&FocusGenerationCounts::connectionLost);
                        }
                        continue;
                    }
                    conn.x11Frames         = std::move(it->second.x11Frames);
                    conn.isX11             = it->second.isX11;
                    conn.lastX11Window     = it->second.lastX11Window;
                    conn.lastX11Root       = it->second.lastX11Root;
                    conn.lastX11Extension  = it->second.lastX11Extension;
                    conn.lastX11Sequence   = it->second.lastX11Sequence;
                    conn.lastXiEvent       = std::move(it->second.lastXiEvent);
                    conn.lastX11KeyboardNs = it->second.lastX11KeyboardNs;
                    conn.lastX11Generation = it->second.lastX11Generation;
                    conn.boundaryKnown     = it->second.boundaryKnown;
                    conn.atBoundary        = it->second.atBoundary;
                    conn.rx            = std::move(it->second.rx);
                    conn.resync        = std::move(it->second.resync);
                    conn.pendingWire   = std::move(it->second.pendingWire);
                    conn.injectedBytes = it->second.injectedBytes;
                    if (it->second.keyboardObjectId != 0U) {
                        conn.keyboardObjectId = it->second.keyboardObjectId;
                        conn.keymapFormat     = it->second.keymapFormat;
                        conn.keymapSize       = it->second.keymapSize;
                        conn.keymapKnown      = it->second.keymapKnown;
                    }
                    if (conn.keyboardObjectId != 0U)
                        applyPendingWireLocked(ino, conn);
                    conn.lastBytesNs = it->second.lastBytesNs;
                    conn.missed      = 0;
                    if (boundaryLost_.contains(ino)) {
                        conn.boundaryKnown = false;
                        conn.atBoundary    = false;
                    }
                }
            }
            // The /proc scan and the netlink dump are not atomic: a live
            // connection can flicker out for one pass. Keep it for a few
            // refreshes instead of dropping focus on a transient miss.
            for (auto& [ino, conn] : connections_) {
                if (next.contains(ino))
                    continue;
                if (conn.missed < 5) {
                    ++conn.missed;
                    next[ino] = std::move(conn);
                }
            }
            for (auto it = unknownBytes_.begin(); it != unknownBytes_.end();) {
                const auto conn = next.find(it->first);
                if (conn == next.end()) {
                    ++it;
                    continue;
                }
                replayUnknownBytesLocked(it->first, conn->second, it->second.tgid, it->second.overflow, it->second.data);
                it = unknownBytes_.erase(it);
            }
            if ((focused_.socketInode != 0U) && !next.contains(focused_.socketInode)) {
                focused_ = {};
                bumpFocusLocked(&FocusGenerationCounts::connectionLost);
            }
            connections_ = std::move(next);
            if (trackedServersFd_ >= 0) {
                for (const auto& [serverInode, conn] : connections_) {
                    (void)conn;
                    if (trackedServerInodes_.insert(serverInode).second) {
                        const __u64 one = 1;
                        if (bpf_map_update_elem(trackedServersFd_, &serverInode, &one, BPF_ANY) != 0) {
                            TD_DEBUG("observer: tracked server map update failed inode=" + std::to_string(serverInode));
                            boundaryLost_.insert(serverInode);
                        }
                    }
                }
                for (auto it = trackedServerInodes_.begin(); it != trackedServerInodes_.end();) {
                    if (!connections_.contains(*it)) {
                        (void)bpf_map_delete_elem(trackedServersFd_, &*it);
                        if (sentBytesFd_ >= 0)
                            (void)bpf_map_delete_elem(sentBytesFd_, &*it);
                        if (lostFd_ >= 0)
                            (void)bpf_map_delete_elem(lostFd_, &*it);
                        if (lostReasonsFd_ >= 0)
                            (void)bpf_map_delete_elem(lostReasonsFd_, &*it);
                        it = trackedServerInodes_.erase(it);
                    } else {
                        ++it;
                    }
                }
            }
            for (const auto& [serverInode, conn] : connections_) {
                if (trackedInodes.contains(conn.clientInode) && !baselineSet_.contains(conn.clientInode))
                    setBaselineLocked(serverInode, conn.clientInode);
            }
            for (auto it = boundaryLost_.begin(); it != boundaryLost_.end();) {
                if (!connections_.contains(*it))
                    it = boundaryLost_.erase(it);
                else
                    ++it;
            }
            bool missingTracked = false;
            for (const uint64_t clientInode : trackedInodes) {
                bool found = false;
                for (const auto& [serverInode, conn] : connections_) {
                    (void)serverInode;
                    if (conn.clientInode == clientInode) {
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    missingTracked = true;
                    break;
                }
            }
            if (missingTracked && refreshRetries_ < 20) {
                ++refreshRetries_;
                refreshRetryPending_ = true;
            } else if (!missingTracked) {
                refreshRetries_ = 0;
            }
        }
        return !connections_.empty();
    }

    int EbpfWaylandObserver::ringCallback(void* context, void* data, size_t size) {
        auto* observer = static_cast<EbpfWaylandObserver*>(context);
        StatTimer callbackTimer{observer->statCallbackNs_, observer->statsEnabled_};
        if (size < offsetof(td_wire_event, data))
            return 0;
        if (size == sizeof(td_wire_event)) {
            observer->onObservation(*static_cast<const td_wire_event*>(data));
            return 0;
        }
        td_wire_event event{};
        std::memcpy(&event, data, size);
        observer->onObservation(event);
        return 0;
    }

    void EbpfWaylandObserver::onObservation(const td_wire_event& event) {
        StatTimer parseTimer{statParseNs_, statsEnabled_};
        if (statsEnabled_) {
            statRecords_.fetch_add(1, std::memory_order_relaxed);
            if (event.kind < statRecordsByKind_.size())
                statRecordsByKind_[event.kind].fetch_add(1, std::memory_order_relaxed);
        }
        if (event.kind == TD_WIRE_LOST) {
            // A read failure on one connection invalidates only that
            // connection's cached byte-stream state.  It does not mean the
            // keyboard focus moved: clearing focused_ here would turn a
            // transient probe/map failure into a false focus change and
            // interrupt an in-flight replacement.
            std::scoped_lock lock(mutex_);
            TD_DEBUG("observer: wire lost event inode=" + std::to_string(event.inode));
            auto it = connections_.find(event.inode);
            if (it != connections_.end()) {
                it->second.rx.clear();
                it->second.resync.clear();
                it->second.keymapKnown   = false;
                it->second.boundaryKnown = false;
                it->second.atBoundary    = false;
            }
            boundaryLost_.insert(event.inode);
            return;
        }
        if (event.kind == TD_WIRE_CLIENT_CONNECT) {
            if (event.inode == 0U)
                return;
            const int32_t pid   = static_cast<int32_t>(event.tgid);
            const bool    isX11 = event.state != 0U;
            // The BPF connect hook matched the display path.  Exclusions
            // (fcitx5's own UI, Xwayland's Wayland connection) and the peer
            // check happen in resolveConnect(); the BPF hook already added
            // the inode to its maps, so a rejected peer is discarded there.
            resolveConnect(event.inode, pid, isX11);
            return;
        }
        if (event.kind == TD_WIRE_CLIENT_BYTES) {
            if (event.length == 0U || event.length > TD_WIRE_CHUNK)
                return;
            std::scoped_lock lock(mutex_);
            processClientBytes(event.inode, static_cast<int32_t>(event.tgid), event.data, event.length);
            return;
        }
        if (event.kind == TD_WIRE_BYTES && (event.length != 0U) && event.length <= TD_WIRE_CHUNK) {
            onBytes(event);
        }
    }

    std::string EbpfWaylandObserver::appIdForClientInode(uint64_t clientInode) {
        std::scoped_lock lock(mutex_);
        const auto it = clientParsers_.find(clientInode);
        if (it == clientParsers_.end())
            return {};
        return std::string(it->second.app_id);
    }

    std::string EbpfWaylandObserver::focusedAppId() {
        uint64_t inode = 0;
        {
            std::scoped_lock lock(mutex_);
            inode = focused_.clientInode;
        }
        return inode != 0U ? appIdForClientInode(inode) : std::string{};
    }

    void EbpfWaylandObserver::processClientBytes(uint64_t clientInode, int32_t tgid, const unsigned char* data, size_t length) {
        (void)tgid;
        if (clientInode == 0U || data == nullptr || length == 0U)
            return;
        if (clientParsers_.size() > 64U && !clientParsers_.contains(clientInode)) {
            auto oldest = clientParsers_.begin();
            for (auto it = clientParsers_.begin(); it != clientParsers_.end(); ++it)
                if (it->second.lastUsed < oldest->second.lastUsed)
                    oldest = it;
            clientParsers_.erase(oldest);
        }
        auto& parser        = clientParsers_[clientInode];
        parser.lastUsed     = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
        auto addUnique = [](uint32_t* ids, uint32_t& count, uint32_t max, uint32_t id) {
            if (id == 0U)
                return;
            for (uint32_t i = 0; i < count; ++i)
                if (ids[i] == id)
                    return;
            if (count < max)
                ids[count++] = id;
        };
        auto contains = [](const uint32_t* ids, uint32_t count, uint32_t id) {
            for (uint32_t i = 0; i < count; ++i)
                if (ids[i] == id)
                    return true;
            return false;
        };
        auto processMessage = [&]() {
            if (parser.opcode == 0U && parser.payload_len >= 8U) {
                size_t pos = 0;
                (void)load32(parser.payload + pos);
                pos += 4;
                const uint32_t ifaceLen = load32(parser.payload + pos);
                pos += 4;
                const size_t ifacePadded = (static_cast<size_t>(ifaceLen) + 3U) & ~static_cast<size_t>(3U);
                if (pos + ifacePadded + 8U <= parser.payload_len) {
                    const uint32_t newId = load32(parser.payload + pos + ifacePadded + 4U);
                    if ((ifaceLen == 7U || ifaceLen == 8U) && std::memcmp(parser.payload + pos, "wl_seat", 7) == 0)
                        addUnique(parser.seat_ids, parser.seat_count, 4U, newId);
                    else if ((ifaceLen == 11U || ifaceLen == 12U) && std::memcmp(parser.payload + pos, "xdg_wm_base", 11) == 0)
                        addUnique(parser.xdg_wm_base_ids, parser.xdg_wm_base_count, 4U, newId);
                }
            } else if (parser.opcode == 2U && parser.size == 16U && parser.payload_len >= 8U) {
                if (contains(parser.xdg_wm_base_ids, parser.xdg_wm_base_count, parser.object_id))
                    addUnique(parser.xdg_surface_ids, parser.xdg_surface_count, 16U, load32(parser.payload));
            } else if (parser.opcode == 3U && parser.size >= 12U && parser.payload_len >= 4U) {
                if (contains(parser.xdg_toplevel_ids, parser.xdg_toplevel_count, parser.object_id)) {
                    const uint32_t len = load32(parser.payload);
                    if (len != 0U && len < sizeof(parser.app_id) && 4U + len <= parser.payload_len) {
                        std::memcpy(parser.app_id, parser.payload + 4U, len);
                        parser.app_id[len] = '\0';
                        EbpfFdSource::instance().updateKeymapAppId(clientInode, parser.app_id);
                    }
                }
            } else if (parser.opcode == 1U && parser.size == 12U && parser.payload_len >= 4U) {
                if (contains(parser.xdg_surface_ids, parser.xdg_surface_count, parser.object_id)) {
                    addUnique(parser.xdg_toplevel_ids, parser.xdg_toplevel_count, 16U, load32(parser.payload));
                } else {
                bool isSeat = false;
                for (uint32_t i = 0; i < parser.seat_count; ++i)
                    if (parser.seat_ids[i] == parser.object_id)
                        isSeat = true;
                if (isSeat) {
                    const uint32_t keyboardId = load32(parser.payload);
                    if (keyboardId != 0U) {
                        int32_t clientPid = 0;
                        {
                            std::scoped_lock trackLock(trackMutex_);
                            const auto       pidIt = trackedClientPids_.find(clientInode);
                            if (pidIt != trackedClientPids_.end())
                                clientPid = pidIt->second;
                        }
                        if (clientPid <= 0)
                            clientPid = EbpfFdSource::instance().pidForInode(clientInode);
                        if (clientPid > 0) {
                            // Keep capturing client requests until the connection is
                            // untracked: xdg_toplevel.set_app_id may arrive after
                            // get_keyboard and is needed for per-app keymap policy.
                            EbpfFdSource::instance().updateKeymapConnection(clientInode, keyboardId, 0, 0, parser.app_id);
                            for (auto& [serverInode, conn] : connections_) {
                                if (conn.clientInode == clientInode) {
                                    // A client may create several wl_keyboard objects on
                                    // one seat (Firefox/GTK do); the first is the one
                                    // its primary input path uses.  Keep it as the focus
                                    // target instead of letting a later auxiliary
                                    // keyboard object redirect injection away from it.
                                    if (conn.keyboardObjectId == 0U)
                                        conn.keyboardObjectId = keyboardId;
                                    applyPendingWireLocked(serverInode, conn);
                                    break;
                                }
                            }
                            TD_DEBUG("observer: client request get_keyboard pid=" + std::to_string(clientPid) + " object=" + std::to_string(keyboardId));
                        }
                    }
                }
                }
            }
            parser.opcode      = 0xFFFFFFFFU;
            parser.size        = 0U;
            parser.payload_len = 0U;
        };
        size_t offset = 0;
        while (offset < length) {
            if (parser.remaining > 0U) {
                const size_t take = parser.remaining < (length - offset) ? parser.remaining : (length - offset);
                if (parser.payload_len < sizeof(parser.payload)) {
                    size_t cap = sizeof(parser.payload) - parser.payload_len;
                    if (cap > take)
                        cap = take;
                    std::memcpy(parser.payload + parser.payload_len, data + offset, cap); // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
                    parser.payload_len += static_cast<uint32_t>(cap);
                }
                parser.remaining -= static_cast<uint32_t>(take);
                offset += take;
                if (parser.remaining == 0U)
                    processMessage();
                continue;
            }
            const size_t need = 8U - parser.header_len;
            const size_t take = need < (length - offset) ? need : (length - offset);
            std::memcpy(parser.header + parser.header_len, data + offset, take); // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
            parser.header_len += static_cast<uint32_t>(take);
            offset += take;
            if (parser.header_len < 8U)
                break;
            parser.object_id    = load32(parser.header);
            const uint32_t word = load32(parser.header + 4); // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
            parser.size         = word >> 16U;
            parser.opcode       = word & 0xffffU;
            parser.header_len   = 0U;
            if (parser.size < 8U || parser.size > 65532U || (parser.size % 4U) != 0U) {
                clientParsers_.erase(clientInode);
                return;
            }
            parser.remaining = parser.size - 8U;
            if (parser.remaining == 0U)
                processMessage();
        }
    }

    void EbpfWaylandObserver::applyKeyboardMessageLocked(uint64_t inode, Connection& conn, uint32_t objectId, uint32_t opcode, uint32_t serial, uint32_t format,
                                                          uint32_t keymapSize) {
        if (opcode == 0U) {
            conn.keyboardObjectId = objectId;
            conn.keymapFormat     = format;
            conn.keymapSize       = keymapSize;
            conn.keymapKnown      = true;
            std::string appId;
            if (const auto parser = clientParsers_.find(conn.clientInode); parser != clientParsers_.end())
                appId = parser->second.app_id;
            EbpfFdSource::instance().updateKeymapConnection(conn.clientInode, objectId, format, keymapSize, appId);
        } else if (opcode == 1U) {
            const bool newFocus = focused_.socketInode != inode || focused_.keyboard != objectId;
            if (newFocus)
                bumpFocusLocked(&FocusGenerationCounts::waylandEnter);
            focused_ = {
                .pid         = static_cast<pid_t>(conn.pid),
                .socketInode = inode,
                .clientInode = conn.clientInode,
                .keyboard    = objectId,
                .serial      = serial,
                .generation  = focusGeneration_,
            };
        } else if (opcode == 2U && focused_.socketInode == inode && focused_.keyboard == objectId) {
            focused_ = {};
            bumpFocusLocked(&FocusGenerationCounts::waylandLeave);
        }
    }

    void EbpfWaylandObserver::applyPendingWireLocked(uint64_t inode, Connection& conn) {
        if (conn.keyboardObjectId == 0U)
            return;
        for (auto it = conn.pendingWire.begin(); it != conn.pendingWire.end();) {
            if (it->objectId != conn.keyboardObjectId) {
                ++it;
                continue;
            }
            const PendingWire message = *it;
            it                        = conn.pendingWire.erase(it);
            applyKeyboardMessageLocked(inode, conn, message.objectId, message.opcode, message.serial, message.format, message.keymapSize);
        }
    }

    void EbpfWaylandObserver::replayUnknownBytesLocked(uint64_t serverInode, Connection& conn, int32_t tgid, bool overflow,
                                                       const std::vector<unsigned char>& data) {
        if (overflow) {
            // We dropped bytes before the connection was identified; never
            // feed a misaligned suffix to the exact parser.
            conn.boundaryKnown = false;
            conn.atBoundary    = false;
            return;
        }
        if (data.empty())
            return;
        if (conn.isX11) {
            // Parse the buffered bytes the same way the live path does, so an
            // X11 focus/key event that arrived before the connection was
            // identified is not dropped.
            td_wire_event event{};
            event.kind         = TD_WIRE_BYTES;
            event.tgid         = static_cast<__u32>(tgid);
            event.inode        = serverInode;
            event.timestamp_ns = static_cast<__u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
            for (size_t offset = 0; offset < data.size(); offset += TD_WIRE_CHUNK) {
                const size_t take = std::min<size_t>(TD_WIRE_CHUNK, data.size() - offset);
                event.length      = static_cast<__u32>(take);
                std::memcpy(event.data, data.data() + offset, take); // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
                onX11Bytes(conn, event);
            }
            return;
        }
        processWaylandBytes(serverInode, conn, tgid, data.data(), data.size());
    }

    // NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic,bugprone-signed-bitwise)
    void EbpfWaylandObserver::onBytes(const td_wire_event& event) {
        std::scoped_lock lock(mutex_);
        auto             it = connections_.find(event.inode);
        if (it == connections_.end()) {
            // The connection may not be registered yet (the /proc scan runs on
            // a tick). Keep a small tail and ask the worker to refresh now, so
            // an enter/key event that arrives right after connect is not lost.
            if (unknownBytes_.size() < 8 || unknownBytes_.contains(event.inode)) {
                auto& slot = unknownBytes_[event.inode];
                slot.tgid  = event.tgid;
                // Keep a contiguous prefix so the exact parser starts on a
                // message boundary.  If it overflows, fail open for this
                // connection instead of parsing a misaligned suffix.
                if (!slot.overflow) {
                    if (slot.data.size() + event.length > 65536U) {
                        slot.overflow = true;
                        slot.data.clear();
                    } else {
                        slot.data.insert(slot.data.end(), event.data, event.data + event.length);
                    }
                }
                requestRefresh();
            }
            return;
        }
        it->second.lastBytesNs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
        if (it->second.isX11) {
            onX11Bytes(it->second, event);
            return;
        }
        processWaylandBytes(event.inode, it->second, event.tgid, event.data, event.length);
    }

    bool EbpfWaylandObserver::tryProtocolResyncLocked(uint64_t inode, Connection& conn) {
        const auto& buf = conn.resync;
        if (buf.size() < 8U)
            return false;
        for (size_t pos = 0; pos + 8U <= buf.size(); ++pos) {
            const uint32_t objectId = load32(buf.data() + pos);
            const uint32_t word     = load32(buf.data() + pos + 4);
            const uint32_t msgSize  = word >> 16U;
            const uint32_t opcode   = word & 0xffffU;
            if (objectId == 0U || objectId > 0x100000U || msgSize < 8U || msgSize > 65532U || (msgSize % 4U) != 0U || opcode > 0x1000U)
                continue;
            if (objectId != 1U && (conn.keyboardObjectId == 0U || objectId != conn.keyboardObjectId))
                continue;
            size_t offset   = pos;
            size_t complete = 0;
            bool   valid    = true;
            while (offset + 8U <= buf.size()) {
                const uint32_t oid = load32(buf.data() + offset);
                const uint32_t w   = load32(buf.data() + offset + 4);
                const uint32_t sz  = w >> 16U;
                const uint32_t op  = w & 0xffffU;
                if (oid == 0U || oid > 0x100000U || sz < 8U || sz > 65532U || (sz % 4U) != 0U || op > 0x1000U) {
                    valid = false;
                    break;
                }
                if (offset + sz > buf.size())
                    break;
                offset += sz;
                ++complete;
            }
            if (!valid || complete == 0U)
                continue;
            if (offset != buf.size() && buf.size() - offset >= 8U)
                continue;
            if (complete < 2U && !(conn.keyboardObjectId != 0U && objectId == conn.keyboardObjectId))
                continue;
            conn.rx.assign(buf.begin() + static_cast<std::ptrdiff_t>(pos), buf.end());
            conn.resync.clear();
            conn.boundaryKnown     = true;
            conn.atBoundary        = false;
            boundaryLost_.erase(inode);
            TD_DEBUG("observer: protocol resync inode=" + std::to_string(inode) + " offset=" + std::to_string(pos) + " messages=" + std::to_string(complete));
            return true;
        }
        return false;
    }

    void EbpfWaylandObserver::processWaylandBytes(uint64_t inode, Connection& conn, int32_t tgid, const unsigned char* data, size_t length) {
        (void)tgid;
        if (!conn.boundaryKnown) {
            if (length != 0U && data != nullptr) {
                conn.resync.insert(conn.resync.end(), data, data + length);
                if (conn.resync.size() > 65536U)
                    conn.resync.erase(conn.resync.begin(), conn.resync.end() - 65536);
            }
            if (!tryProtocolResyncLocked(inode, conn))
                return;
        } else if (length != 0U && data != nullptr) {
            conn.rx.insert(conn.rx.end(), data, data + length);
        }
        while (conn.rx.size() >= 8U) {
            const uint32_t objectId = load32(conn.rx.data());
            const uint32_t word     = load32(conn.rx.data() + 4);
            const uint32_t msgSize  = word >> 16U;
            const uint32_t opcode   = word & 0xffffU;
            if (msgSize < 8U || msgSize > 65532U || (msgSize % 4U) != 0U) {
                conn.resync = std::move(conn.rx);
                conn.rx.clear();
                conn.boundaryKnown = false;
                conn.atBoundary    = false;
                return;
            }
            if (conn.rx.size() < msgSize)
                break;
            if (conn.keyboardObjectId != 0U && objectId == conn.keyboardObjectId) {
                if (opcode == 0U && msgSize == 16U) {
                    const uint32_t format     = load32(conn.rx.data() + 8);
                    const uint32_t keymapSize = load32(conn.rx.data() + 12);
                    applyKeyboardMessageLocked(inode, conn, objectId, 0U, 0U, format, keymapSize);
                    TD_DEBUG("observer: keymap object=" + std::to_string(objectId) + " format=" + std::to_string(format) + " size=" + std::to_string(keymapSize) +
                                " pid=" + std::to_string(conn.pid));
                } else if (opcode == 1U && msgSize >= 20U) {
                    const uint32_t serial = load32(conn.rx.data() + 8);
                    applyKeyboardMessageLocked(inode, conn, objectId, 1U, serial, 0U, 0U);
                    TD_DEBUG("observer: enter object=" + std::to_string(objectId) + " serial=" + std::to_string(serial) + " pid=" + std::to_string(conn.pid));
                } else if (opcode == 2U && msgSize == 16U) {
                    const uint32_t serial = load32(conn.rx.data() + 8);
                    applyKeyboardMessageLocked(inode, conn, objectId, 2U, serial, 0U, 0U);
                    TD_DEBUG("observer: leave object=" + std::to_string(objectId) + " serial=" + std::to_string(serial) + " pid=" + std::to_string(conn.pid));
                }
            } else if (conn.keyboardObjectId == 0U) {
                // The wl_keyboard object id is only trusted when it comes from
                // the client's wl_seat.get_keyboard request (new_id) or from a
                // keymap event on an object already known to be the keyboard.
                // Guessing from opcode/size alone matches wl_output.mode,
                // wl_seat.name and wl_data_device.enter, and sending a
                // wl_keyboard.keymap event to a non-keyboard object makes the
                // client abort with a protocol error.
                if (opcode == 1U && msgSize >= 20U) {
                    const uint32_t serial = load32(conn.rx.data() + 8);
                    if (conn.pendingWire.size() >= 64U)
                        conn.pendingWire.pop_front();
                    conn.pendingWire.push_back({.objectId = objectId, .opcode = 1U, .serial = serial});
                } else if (opcode == 2U && msgSize == 16U) {
                    const uint32_t serial = load32(conn.rx.data() + 8);
                    if (conn.pendingWire.size() >= 64U)
                        conn.pendingWire.pop_front();
                    conn.pendingWire.push_back({.objectId = objectId, .opcode = 2U, .serial = serial});
                }
            }
            conn.rx.erase(conn.rx.begin(), conn.rx.begin() + msgSize);
        }
        conn.atBoundary = conn.rx.empty();
        if (conn.rx.size() > 65536U) {
            conn.resync.assign(conn.rx.end() - 65536, conn.rx.end());
            conn.rx.clear();
            conn.boundaryKnown = false;
            conn.atBoundary    = false;
        }
    }

    bool EbpfWaylandObserver::focusedX11(uint32_t window, uint32_t root, uint8_t xiExtension, EbpfX11Target& result) {
        if ((window == 0U) || (root == 0U))
            return false;
        std::scoped_lock lock(mutex_);
        if (!worker_.joinable() || (x11Server_ == 0))
            return false;
        const uint64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        EbpfX11Target found{};
        for (const auto& [serverInode, conn] : connections_) {
            if (!conn.isX11 || !conn.boundaryKnown || (conn.lastX11KeyboardNs == 0U) || now < conn.lastX11KeyboardNs || now - conn.lastX11KeyboardNs > 15000000000ULL || conn.lastX11Window != window ||
                conn.lastX11Root != root || ((conn.lastX11Extension != 0U) && conn.lastX11Extension != xiExtension))
                continue;
            if ((found.pid != 0) && found.socketInode != serverInode)
                return false;
            found = {
                .pid         = static_cast<pid_t>(conn.pid),
                .socketInode = serverInode,
                .clientInode = conn.clientInode,
                .window      = window,
                .root        = root,
                .extension   = conn.lastX11Extension,
                .sequence    = conn.lastX11Sequence,
                .generation  = conn.lastX11Generation,
                .xiEvent     = conn.lastXiEvent,
            };
        }
        if (found.pid == 0)
            return false;
        result = std::move(found);
        return true;
    }

    bool EbpfWaylandObserver::stillFocusedX11(const EbpfX11Target& expected) {
        std::scoped_lock lock(mutex_);
        auto             it = connections_.find(expected.socketInode);
        if (it == connections_.end())
            return false;
        const auto& conn = it->second;
        return conn.isX11 && conn.boundaryKnown && std::cmp_equal(conn.pid, expected.pid) && conn.clientInode == expected.clientInode && conn.lastX11Window == expected.window &&
            conn.lastX11Root == expected.root && conn.lastX11Generation == expected.generation;
    }

    void EbpfWaylandObserver::onX11Bytes(Connection& conn, const td_wire_event& event) {
        if (!conn.boundaryKnown)
            return;
        const auto apply = [&](std::span<const unsigned char> bytes) {
            const auto kind = static_cast<uint8_t>(bytes[0] & 0x7fU);
            uint32_t   root      = 0;
            uint32_t   window    = 0;
            uint8_t    extension = 0;
            if (kind == XCB_FOCUS_IN || kind == XCB_FOCUS_OUT) {
                const uint32_t focusWindow = load32(bytes.data() + 4);
                if (kind == XCB_FOCUS_IN && focusWindow != 0U) {
                    if (conn.lastX11Window != focusWindow) {
                        conn.lastX11Window     = focusWindow;
                        conn.lastX11Generation = bumpFocusLocked(&FocusGenerationCounts::x11FocusIn);
                    }
                } else if (kind == XCB_FOCUS_OUT) {
                    conn.lastX11Window     = 0;
                    conn.lastX11Generation = bumpFocusLocked(&FocusGenerationCounts::x11FocusOut);
                }
                return;
            }
            if (kind == XCB_KEY_PRESS || kind == XCB_KEY_RELEASE) {
                if (bytes[1] < 8 || bytes[30] > 1)
                    return;
                root   = load32(bytes.data() + 8);
                window = load32(bytes.data() + 12);
            } else if (kind == 35) { // XInput2 GenericEvent
                const uint32_t extraWords = load32(bytes.data() + 4);
                if (extraWords > 1024 || 32 + (static_cast<size_t>(extraWords * 4)) > bytes.size())
                    return;
                const auto type = static_cast<uint16_t>(static_cast<uint16_t>(bytes[8]) | static_cast<uint16_t>(static_cast<uint16_t>(bytes[9]) << 8U));
                if (type != 2 && type != 3)
                    return; // XI_KeyPress / XI_KeyRelease
                extension = bytes[1];
                root      = load32(bytes.data() + 20);
                window    = load32(bytes.data() + 24);
            } else {
                return;
            }
            if ((root == 0U) || (window == 0U))
                return;
            if (conn.lastX11Window != window || conn.lastX11Root != root)
                conn.lastX11Generation = bumpFocusLocked(&FocusGenerationCounts::x11KeyTarget);
            conn.lastX11Window    = window;
            conn.lastX11Root      = root;
            conn.lastX11Extension = extension;
            conn.lastXiEvent.clear();
            if (extension != 0U) {
                conn.lastXiEvent.assign(bytes.begin(), bytes.end());
            }
            std::memcpy(&conn.lastX11Sequence, bytes.data() + 2, sizeof(uint16_t));
            conn.lastX11KeyboardNs = event.timestamp_ns;
        };
        conn.boundaryKnown = conn.x11Frames.feed({event.data, event.length}, apply);
        conn.atBoundary = conn.x11Frames.atBoundary();
    }

    // NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic,bugprone-signed-bitwise)
    void EbpfWaylandObserver::reapTrackedClients() {
        std::vector<std::pair<uint64_t, int32_t>> entries;
        {
            std::scoped_lock lock(trackMutex_);
            entries.reserve(trackedClientPids_.size());
            for (const auto& [inode, pid] : trackedClientPids_)
                entries.emplace_back(inode, pid);
        }
        for (const auto& [inode, pid] : entries) {
            if (pid <= 0)
                continue;
            const int pfd = static_cast<int>(syscall(SYS_pidfd_open, pid, 0));
            bool      dead = false;
            if (pfd < 0) {
                dead = errno == ESRCH;
            } else {
                struct pollfd probe{.fd = pfd, .events = POLLIN, .revents = 0};
                const int     rc = poll(&probe, 1, 0);
                close(pfd);
                dead = rc > 0 && (probe.revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) != 0;
            }
            if (dead)
                untrackClientInode(inode);
        }
    }

    void EbpfWaylandObserver::requestRefresh() {
        {
            std::scoped_lock lock(refreshMutex_);
            refreshRequested_ = true;
        }
        refreshCv_.notify_one();
    }

    void EbpfWaylandObserver::refreshLoop() {
        using namespace std::chrono_literals;
        using Clock = std::chrono::steady_clock;
        constexpr auto kWatchdog   = 500ms;
        constexpr auto kRetryDelay = 10ms;
        auto           nextRefresh = Clock::now();
        while (!stop_.load(std::memory_order_acquire)) {
            bool requested = false;
            {
                std::unique_lock lock(refreshMutex_);
                while (!stop_.load(std::memory_order_acquire) && !refreshRequested_ && Clock::now() < nextRefresh) {
                    refreshCv_.wait_until(lock, nextRefresh, [this] {
                        return stop_.load(std::memory_order_acquire) || refreshRequested_;
                    });
                }
                if (stop_.load(std::memory_order_acquire))
                    break;
                requested         = refreshRequested_;
                refreshRequested_ = false;
            }
            const auto now = Clock::now();
            if (!requested && now < nextRefresh)
                continue;
            if (statsEnabled_) {
                if (requested)
                    statRefreshWakesRequested_.fetch_add(1, std::memory_order_relaxed);
                else
                    statRefreshWakesDeadline_.fetch_add(1, std::memory_order_relaxed);
            }
            StatTimer  timer{statRefreshTotalNs_, statsEnabled_};
            bool       retry = false;
            refreshRetryPending_ = false;
            try {
                verifyPendingConnects();
                reapTrackedClients();
                (void)refreshConnections();
                retry = refreshRetryPending_;
            } catch (const std::filesystem::filesystem_error&) {
                std::scoped_lock lock(mutex_);
                focused_ = {};
                bumpFocusLocked(&FocusGenerationCounts::refreshError);
            }
            if (statsEnabled_)
                statRefreshRuns_.fetch_add(1, std::memory_order_relaxed);
            refreshCount_.fetch_add(1, std::memory_order_release);
            const auto done = Clock::now();
            nextRefresh     = done + kWatchdog;
            if (retry) {
                if (statsEnabled_)
                    statRefreshRetries_.fetch_add(1, std::memory_order_relaxed);
                nextRefresh = std::min(nextRefresh, done + kRetryDelay);
            }
        }
    }

    void EbpfWaylandObserver::run() {
        uint64_t lastLostGeneration = 0;
        while (!stop_.load(std::memory_order_acquire)) {
            const int pollResult = ring_buffer__poll(ring_, 100);
            if (statsEnabled_) {
                statPollCalls_.fetch_add(1, std::memory_order_relaxed);
                if (pollResult > 0) {
                    statPollWithRecords_.fetch_add(1, std::memory_order_relaxed);
                } else if (pollResult == 0) {
                    statPollTimeouts_.fetch_add(1, std::memory_order_relaxed);
                } else if (pollResult != -EINTR) {
                    statPollErrors_.fetch_add(1, std::memory_order_relaxed);
                }
            }
            if (pollResult < 0 && pollResult != -EINTR) {
                std::scoped_lock lock(mutex_);
                focused_ = {};
                bumpFocusLocked(&FocusGenerationCounts::wirePollError);
                break;
            }
            /* Drain the per-inode loss counters: only the connection that
             * actually lost bytes has its cached state invalidated; unrelated
             * clients keep theirs.  The BPF side bumps lost_events on every
             * loss so an idle poll can skip the hash walk without delaying
             * loss detection. */
            uint64_t generation = 0;
            bool     haveGeneration = false;
            if (lostEventsMapped_ != nullptr) {
                generation     = __atomic_load_n(lostEventsMapped_, __ATOMIC_ACQUIRE);
                haveGeneration = true;
            } else if (lostEventsFd_ >= 0) {
                const __u32 zero = 0;
                haveGeneration = bpf_map_lookup_elem(lostEventsFd_, &zero, &generation) == 0;
            }
            if (haveGeneration && generation == lastLostGeneration) {
                if (statsEnabled_)
                    statLostDrainSkipped_.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            if (haveGeneration)
                lastLostGeneration = generation;
            const auto drainStart = statsEnabled_ ? nowNs() : 0;
            if (statsEnabled_)
                statLostMapScans_.fetch_add(1, std::memory_order_relaxed);
            bool     anyLoss = false;
            uint64_t lostKey = 0;
            bool     first   = true;
            for (;;) {
                uint64_t nextKey = 0;
                if (bpf_map_get_next_key(lostFd_, first ? nullptr : &lostKey, &nextKey) != 0)
                    break;
                first   = false;
                lostKey = nextKey;
                uint64_t lostValue = 0;
                if (bpf_map_lookup_elem(lostFd_, &lostKey, &lostValue) != 0) {
                    (void)bpf_map_delete_elem(lostFd_, &lostKey);
                    continue;
                }
                if (lostValue > 0) {
                    anyLoss = true;
                    __u32 reason = 0;
                    if (lostReasonsFd_ >= 0) {
                        (void)bpf_map_lookup_elem(lostReasonsFd_, &lostKey, &reason);
                        (void)bpf_map_delete_elem(lostReasonsFd_, &lostKey);
                    }
                    TD_DEBUG("observer: lost " + std::to_string(lostValue) + " events for inode " + std::to_string(lostKey) + " reasons=0x" + std::to_string(reason));
                    std::scoped_lock lock(mutex_);
                    if (lostKey != 0U) {
                        auto connIt = connections_.find(lostKey);
                        if (connIt != connections_.end()) {
                            auto& conn = connIt->second;
                            conn.rx.clear();
                            conn.resync.clear();
                            conn.keymapKnown       = false;
                            conn.boundaryKnown     = false;
                            conn.atBoundary        = false;
                        }
                        boundaryLost_.insert(lostKey);
                    }
                }
                (void)bpf_map_delete_elem(lostFd_, &lostKey);
            }
            if (statsEnabled_) {
                const uint64_t drainNs = nowNs() - drainStart;
                statLostDrainCalls_.fetch_add(1, std::memory_order_relaxed);
                if (anyLoss) {
                    statLostDrainWithLoss_.fetch_add(1, std::memory_order_relaxed);
                    statLostDrainLossNs_.fetch_add(drainNs, std::memory_order_relaxed);
                } else {
                    statLostDrainEmpty_.fetch_add(1, std::memory_order_relaxed);
                    statLostDrainEmptyNs_.fetch_add(drainNs, std::memory_order_relaxed);
                }
            }
        }
    }
} // namespace td
