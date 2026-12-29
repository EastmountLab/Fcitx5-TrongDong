/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "fd-guard.hpp"
#include <array>
#include <cerrno>
#include <climits>
#include <cstdint>
#include <cstring>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <linux/sock_diag.h>
#include <linux/unix_diag.h>
#include <string>
#include <sys/socket.h>
#include <unordered_map>

namespace td::unixdiag {

struct Entry {
    uint64_t peer = 0;
    std::string name;
};

struct ParseState {
    bool complete = false;
    bool interrupted = false;
    bool stop = false;
};

// Parse one SOCK_DIAG netlink datagram.  Returns false when the datagram
// is truncated or malformed; the caller must then treat the dump as
// incomplete and never use it to prove a socket is absent.
inline bool parseDatagram(const char* data, size_t size,
                          std::unordered_map<uint64_t, Entry>& result, ParseState& state,
                          bool includeUnconnected = false) {
    if (size > static_cast<size_t>(INT_MAX))
        return false;
    int bytes = static_cast<int>(size);
    auto* nl = reinterpret_cast<nlmsghdr*>(const_cast<char*>(data));
    for (; NLMSG_OK(nl, bytes); nl = NLMSG_NEXT(nl, bytes)) {
        if ((nl->nlmsg_flags & NLM_F_DUMP_INTR) != 0)
            state.interrupted = true;
        if (nl->nlmsg_type == NLMSG_DONE) {
            int status = 0;
            if (nl->nlmsg_len >= NLMSG_LENGTH(sizeof(status)))
                std::memcpy(&status, NLMSG_DATA(nl), sizeof(status));
            state.complete = status == 0;
            state.stop = true;
            return true;
        }
        if (nl->nlmsg_type == NLMSG_ERROR) {
            state.stop = true;
            return true;
        }
        if (nl->nlmsg_type != SOCK_DIAG_BY_FAMILY ||
            static_cast<size_t>(nl->nlmsg_len) <
                static_cast<size_t>(NLMSG_LENGTH(sizeof(unix_diag_msg))))
            continue;
        const auto* diag = static_cast<const unix_diag_msg*>(NLMSG_DATA(nl));
        if (diag->udiag_family != AF_UNIX || diag->udiag_type != SOCK_STREAM)
            continue;
        uint64_t peer = 0;
        std::string name;
        int attrBytes = static_cast<int>(nl->nlmsg_len) - NLMSG_LENGTH(sizeof(unix_diag_msg));
        auto* attr = reinterpret_cast<rtattr*>(static_cast<char*>(NLMSG_DATA(nl)) +
                                               NLMSG_ALIGN(sizeof(unix_diag_msg)));
        for (; RTA_OK(attr, attrBytes); attr = RTA_NEXT(attr, attrBytes)) {
            if (attr->rta_type == UNIX_DIAG_PEER && RTA_PAYLOAD(attr) >= sizeof(uint32_t)) {
                uint32_t value = 0;
                std::memcpy(&value, RTA_DATA(attr), sizeof(value));
                peer = value;
            } else if (attr->rta_type == UNIX_DIAG_NAME && RTA_PAYLOAD(attr) > 0) {
                name.assign(static_cast<const char*>(RTA_DATA(attr)), RTA_PAYLOAD(attr));
                if (!name.empty() && name[0] == '\0') {
                    // Abstract socket: keep the leading NUL as '@' so it
                    // compares with the "@" + path form.
                    name[0] = '@';
                } else {
                    // Pathname socket: sun_path is NUL terminated and may
                    // carry trailing NUL padding.
                    while (!name.empty() && name.back() == '\0')
                        name.pop_back();
                }
            }
        }
        if (includeUnconnected || peer != 0U || !name.empty())
            result.emplace(diag->udiag_ino, Entry{.peer = peer, .name = std::move(name)});
    }
    // Trailing bytes that do not form a complete nlmsghdr mean the
    // datagram was cut short: the dump is incomplete.
    if (!state.stop && bytes != 0)
        return false;
    return true;
}

enum class LookupStatus { Found, Missing, Unavailable };

struct LookupResult {
    LookupStatus status = LookupStatus::Unavailable;
    Entry        entry;
};

inline LookupResult lookupInode(uint64_t inode) {
    if (inode == 0 || inode > UINT32_MAX)
        return {};
    const FdGuard fd(socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC, NETLINK_SOCK_DIAG));
    if (!fd.isValid())
        return {};
    struct Request {
        nlmsghdr      nl;
        unix_diag_req req;
    } req{};
    req.nl.nlmsg_len        = sizeof(req);
    req.nl.nlmsg_type       = SOCK_DIAG_BY_FAMILY;
    req.nl.nlmsg_flags      = NLM_F_REQUEST;
    req.nl.nlmsg_seq        = 1;
    req.req.sdiag_family    = AF_UNIX;
    req.req.udiag_states    = ~0U;
    req.req.udiag_ino       = static_cast<uint32_t>(inode);
    req.req.udiag_show      = UDIAG_SHOW_PEER | UDIAG_SHOW_NAME;
    req.req.udiag_cookie[0] = req.req.udiag_cookie[1] = UINT32_MAX;
    sockaddr_nl kernel{};
    kernel.nl_family = AF_NETLINK;
    if (sendto(fd.get(), &req, sizeof(req), 0, reinterpret_cast<const sockaddr*>(&kernel), sizeof(kernel)) !=
        static_cast<ssize_t>(sizeof(req)))
        return {};

    alignas(nlmsghdr) std::array<char, 512> buffer;
    sockaddr_nl sender{};
    iovec       iov{.iov_base = buffer.data(), .iov_len = buffer.size()};
    msghdr      msg{};
    msg.msg_name    = &sender;
    msg.msg_namelen = sizeof(sender);
    msg.msg_iov     = &iov;
    msg.msg_iovlen  = 1;
    // Exact requests are answered during sendto(). If there is no usable
    // reply, fall back to the existing dump instead of assuming absence.
    const ssize_t size = recvmsg(fd.get(), &msg, MSG_DONTWAIT);
    if (size < static_cast<ssize_t>(sizeof(nlmsghdr)) ||
        (msg.msg_flags & MSG_TRUNC) != 0 || msg.msg_namelen != sizeof(sender) ||
        sender.nl_family != AF_NETLINK || sender.nl_pid != 0 || sender.nl_groups != 0)
        return {};
    const auto* nl = reinterpret_cast<const nlmsghdr*>(buffer.data());
    if (nl->nlmsg_len != static_cast<size_t>(size) || nl->nlmsg_seq != req.nl.nlmsg_seq)
        return {};
    if (nl->nlmsg_type == NLMSG_ERROR) {
        if (nl->nlmsg_len < NLMSG_LENGTH(sizeof(nlmsgerr)))
            return {};
        const auto* err = static_cast<const nlmsgerr*>(NLMSG_DATA(nl));
        if (err->error == -ENOENT)
            return {.status = LookupStatus::Missing, .entry = {}};
        return {};
    }
    if (nl->nlmsg_type != SOCK_DIAG_BY_FAMILY || nl->nlmsg_flags != 0)
        return {};
    std::unordered_map<uint64_t, Entry> result;
    ParseState state;
    if (!parseDatagram(buffer.data(), static_cast<size_t>(size), result, state, true))
        return {};
    const auto it = result.find(inode);
    if (it == result.end())
        return {};
    return {.status = LookupStatus::Found, .entry = std::move(it->second)};
}

} // namespace td::unixdiag
