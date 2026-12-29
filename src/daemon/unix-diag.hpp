/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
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
                          std::unordered_map<uint64_t, Entry>& result, ParseState& state) {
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
        if (peer != 0U || !name.empty())
            result.emplace(diag->udiag_ino, Entry{.peer = peer, .name = std::move(name)});
    }
    // Trailing bytes that do not form a complete nlmsghdr mean the
    // datagram was cut short: the dump is incomplete.
    if (!state.stop && bytes != 0)
        return false;
    return true;
}

} // namespace td::unixdiag
