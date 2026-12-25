/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "fd-source.hpp"
#include "wayland-observer.hpp"
#include "fcitx/log.hpp"
#include "received-fd.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cerrno>
#include <cstdio>
#include <poll.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace td {
    namespace {

        // The peer must be an application of the current user, not ourselves.
        bool validPeer(int fd, int32_t& pid) {
            struct ucred peer{};
            socklen_t    length = sizeof(peer);
            if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &length) != 0 || length != sizeof(peer) || peer.uid != getuid() || peer.pid <= 0 || peer.pid == getpid())
                return false;
            pid = peer.pid;
            return true;
        }

    } // namespace

    EbpfFdSource& EbpfFdSource::instance() {
        // Never destroyed: the singletons are constructed in dependency order
        // (keyboard -> observer -> fd-source) and would otherwise be destroyed
        // in reverse while the keyboard's shutdown() still calls into them.
        static EbpfFdSource* source = new EbpfFdSource();
        return *source;
    }

    EbpfFdSource::EbpfFdSource(std::string socket_name) : name_(std::move(socket_name)) {}

    EbpfFdSource::~EbpfFdSource() {
        stop();
    }

    bool EbpfFdSource::start() {
        if (worker_.joinable())
            return true;
        initializeKeymapCache();
        const int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (fd < 0)
            return false;
        struct sockaddr_un address{};
        const socklen_t length = name_.empty()
            ? td_ebpf_fd_address(&address)
            : td_ebpf_fd_address_named(&address, name_.data(), name_.size());
        if (length == 0) {
            close(fd);
            return false;
        }
        if (bind(fd, reinterpret_cast<const struct sockaddr*>(&address), length) != 0) {
            close(fd);
            return false;
        }
        if (listen(fd, 64) != 0) {
            close(fd);
            return false;
        }
        socket_ = fd;
        stop_.store(false, std::memory_order_release);
        worker_ = std::thread(&EbpfFdSource::run, this);
        return true;
    }

    void EbpfFdSource::stop() {
        stop_.store(true, std::memory_order_release);
        if (worker_.joinable())
            worker_.join();
        if (socket_ >= 0) {
            close(socket_);
            socket_ = -1;
        }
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
            pendingKeymaps_.clear();
            asciiTables_.clear();
            rebindTables_.clear();
            keymapConnections_.clear();
            keymapConnectionsByPid_.clear();
            closeMetadataMapLocked();
            closeAppConfigMapLocked();
        }
        for (const auto& [inode, cookie] : entries) {
            if (unregistrar)
                unregistrar(cookie);
            EbpfWaylandObserver::instance().untrackClientInode(inode);
        }
        char cachePath[128];
        if (td_ebpf_keymap_cache_path(cachePath, sizeof(cachePath)) > 0) {
            (void)unlink(cachePath);
            char extPath[160];
            (void)snprintf(extPath, sizeof(extPath), "%s.xkb", cachePath);
            (void)unlink(extPath);
        }
    }

    void EbpfFdSource::run() {
        using Clock = std::chrono::steady_clock;
        constexpr size_t maxConnections = 256;
        constexpr size_t maxConnectionsPerPid = 8;
        constexpr size_t acceptBudget = 32;
        constexpr size_t packetBudget = 8;
        constexpr auto handshakeTimeout = std::chrono::seconds(3);
        struct Connection {
            FdGuard fd;
            int32_t pid;
            Clock::time_point deadline;
            bool announced = false;
        };
        std::vector<Connection> connections;
        while (!stop_.load(std::memory_order_acquire)) {
            const auto now = Clock::now();
            std::erase_if(connections, [&](const auto& c) {
                return !c.announced && c.deadline <= now;
            });
            std::vector<struct pollfd> descriptors;
            descriptors.reserve(connections.size() + 1);
            descriptors.push_back({.fd = socket_, .events = POLLIN, .revents = 0});
            for (const auto& connection : connections)
                descriptors.push_back({.fd = connection.fd.get(), .events = POLLIN, .revents = 0});
            const int ready = poll(descriptors.data(), descriptors.size(), 200);
            // Reap dead clients and resolve inherited sockets whose family was
            // not known when the shim first reported them.
            std::vector<uint64_t>                      familyInodes;
            std::vector<std::pair<uint64_t, uint64_t>> deadEntries;
            SocketUnregistrar                          unregistrar;
            {
                std::scoped_lock lock(mutex_);
                unregistrar = unregistrar_;
                for (auto it = targets_.begin(); it != targets_.end();) {
                    if (it->second.family == 0U)
                        familyInodes.push_back(it->first);
                    int  pidfd = static_cast<int>(syscall(SYS_pidfd_open, it->second.pid, 0));
                    bool dead  = false;
                    if (pidfd < 0) {
                        dead = errno == ESRCH;
                    } else {
                        struct pollfd probe = {.fd = pidfd, .events = 0, .revents = 0};
                        const int     rc    = poll(&probe, 1, 0);
                        close(pidfd);
                        dead = rc > 0 && (probe.revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) != 0;
                    }
                    if (dead) {
                        deadEntries.emplace_back(it->first, it->second.cookie);
                        keymapBase_.erase(it->first);
                        pendingKeymaps_.erase(it->first);
                        asciiTables_.erase(it->first);
                        rebindTables_.erase(it->first);
                        keymapConnections_.erase(it->first);
                        it = targets_.erase(it);
                    } else {
                        ++it;
                    }
                }
            }
            for (const uint64_t inode : familyInodes) {
                const uint32_t family = EbpfWaylandObserver::instance().familyForInode(inode);
                if (family == 0U)
                    continue;
                std::scoped_lock lock(mutex_);
                auto             it = targets_.find(inode);
                if (it != targets_.end() && it->second.family == 0U)
                    it->second.family = family;
            }
            for (const auto& [inode, cookie] : deadEntries) {
                if (unregistrar && cookie != 0U)
                    unregistrar(cookie);
                EbpfWaylandObserver::instance().untrackClientInode(inode);
            }
            if (ready <= 0)
                continue;
            if ((static_cast<unsigned>(descriptors[0].revents) & static_cast<unsigned>(POLLERR | POLLNVAL)) != 0U)
                break;
            const size_t polledConnections = connections.size();
            if ((static_cast<unsigned>(descriptors[0].revents) & static_cast<unsigned>(POLLIN)) != 0U) {
                for (size_t i = 0; i < acceptBudget; ++i) {
                    FdGuard conn(accept4(socket_, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK));
                    if (!conn.isValid())
                        break;
                    int32_t pid = 0;
                    if (connections.size() >= maxConnections || !validPeer(conn.get(), pid) ||
                        std::ranges::count(connections, pid, &Connection::pid) >=
                            static_cast<std::ptrdiff_t>(maxConnectionsPerPid))
                        continue;
                    connections.push_back({.fd = std::move(conn), .pid = pid,
                                           .deadline = Clock::now() + handshakeTimeout});
                }
            }
            // Only the connections polled above have a matching descriptor
            // entry.  Newly accepted connections are polled on the next loop.
            // Iterate backwards so erasing a closed connection does not shift
            // the indices of the remaining polled connections.
            for (size_t n = polledConnections; n > 0; --n) {
                const size_t index   = n - 1;
                const short  revents = descriptors[index + 1].revents;
                if (revents == 0)
                    continue;
                bool open = true;
                if ((static_cast<unsigned>(revents) & static_cast<unsigned>(POLLIN)) != 0U) {
                    for (size_t i = 0; i < packetBudget; ++i) {
                        struct td_ebpf_fd_message                  payload{};
                        struct iovec                                  iov{.iov_base = &payload, .iov_len = sizeof(payload)};
                        alignas(cmsghdr) std::array<char, CMSG_SPACE(sizeof(int) * 4)> control{};
                        struct msghdr                                 message{};
                        message.msg_iov        = &iov;
                        message.msg_iovlen     = 1;
                        message.msg_control    = control.data();
                        message.msg_controllen = control.size();
                        const ssize_t received = recvmsg(connections[index].fd.get(), &message, MSG_CMSG_CLOEXEC | MSG_DONTWAIT);
                        if (received < 0) {
                            if (errno == EINTR)
                                continue;
                            if (errno != EAGAIN && errno != EWOULDBLOCK)
                                open = false;
                            break;
                        }
                        ipc::ReceivedFd ancillary(message);
                        if (!ipc::validDatagram(static_cast<size_t>(received), sizeof(payload),
                                                message.msg_flags) || !ancillary.valid()) {
                            open = false;
                            break;
                        }
                        auto& connection = connections[index];
                        const bool keymap = payload.family == TD_EBPF_FAMILY_KEYMAP;
                        const bool registration = payload.family == TD_EBPF_FAMILY_TRACK ||
                            payload.family == TD_EBPF_FAMILY_WAYLAND ||
                            payload.family == TD_EBPF_FAMILY_X11 || payload.family == 0;
                        if (payload.version != TD_EBPF_FD_VERSION || payload.pid != connection.pid ||
                            !(keymap || (registration && ancillary.hasFd())))
                            continue;
                        connection.announced = true;
                        handle(connection.fd.get(), FdGuard(ancillary.release()), payload,
                               connection.pid);
                    }
                }
                if (!open || (static_cast<unsigned>(revents) & static_cast<unsigned>(POLLHUP | POLLERR | POLLNVAL)) != 0U) {
                    connections.erase(connections.begin() + static_cast<std::ptrdiff_t>(index));
                }
            }
        }
    }

} // namespace td
