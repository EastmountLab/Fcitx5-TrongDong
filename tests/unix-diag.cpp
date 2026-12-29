/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "unix-diag.hpp"
#include "linux-preflight.hpp"

#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unordered_map>
#include <vector>

namespace {

using td::unixdiag::Entry;
using td::unixdiag::ParseState;

struct DumpBuilder {
    std::vector<char> bytes;

    size_t addMessage(uint16_t type, uint16_t flags, const void* payload, size_t payloadLen) {
        const size_t offset = bytes.size();
        const size_t length = NLMSG_LENGTH(payloadLen);
        bytes.resize(offset + NLMSG_ALIGN(length), 0);
        auto* nl = reinterpret_cast<nlmsghdr*>(bytes.data() + offset);
        nl->nlmsg_len = static_cast<uint32_t>(length);
        nl->nlmsg_type = type;
        nl->nlmsg_flags = flags;
        nl->nlmsg_seq = 1;
        nl->nlmsg_pid = 0;
        if (payloadLen != 0)
            std::memcpy(NLMSG_DATA(nl), payload, payloadLen);
        return offset;
    }

    void addDiag(uint32_t ino, uint32_t peer, const std::string& name, uint16_t flags = 0) {
        std::vector<char> payload(sizeof(unix_diag_msg), 0);
        auto* diag = reinterpret_cast<unix_diag_msg*>(payload.data());
        diag->udiag_family = AF_UNIX;
        diag->udiag_type = SOCK_STREAM;
        diag->udiag_ino = ino;
        if (peer != 0U) {
            const size_t offset = payload.size();
            payload.resize(offset + RTA_ALIGN(RTA_LENGTH(sizeof(uint32_t))), 0);
            auto* attr = reinterpret_cast<rtattr*>(payload.data() + offset);
            attr->rta_type = UNIX_DIAG_PEER;
            attr->rta_len = static_cast<unsigned short>(RTA_LENGTH(sizeof(uint32_t)));
            std::memcpy(RTA_DATA(attr), &peer, sizeof(peer));
        }
        if (!name.empty()) {
            const size_t offset = payload.size();
            payload.resize(offset + RTA_ALIGN(RTA_LENGTH(name.size())), 0);
            auto* attr = reinterpret_cast<rtattr*>(payload.data() + offset);
            attr->rta_type = UNIX_DIAG_NAME;
            attr->rta_len = static_cast<unsigned short>(RTA_LENGTH(name.size()));
            std::memcpy(RTA_DATA(attr), name.data(), name.size());
        }
        addMessage(SOCK_DIAG_BY_FAMILY, flags, payload.data(), payload.size());
    }

    void addDone(int status, uint16_t flags = 0) {
        addMessage(NLMSG_DONE, flags, &status, sizeof(status));
    }
    void addError(int error) { addMessage(NLMSG_ERROR, 0, &error, sizeof(error)); }
};

void testExactLookup() {
    using td::unixdiag::LookupStatus;
    using td::unixdiag::lookupInode;
    int sockets[2]{};
    assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) == 0);
    FdGuard client(sockets[0]), peer(sockets[1]);
    const auto inode = [](int fd) {
        struct stat st{};
        assert(fstat(fd, &st) == 0);
        return static_cast<uint64_t>(st.st_ino);
    };
    const auto clientInode = inode(client.get());
    const auto peerInode = inode(peer.get());
    const auto connected = lookupInode(clientInode);
    assert(connected.status == LookupStatus::Found && connected.entry.peer == peerInode);
    assert(lookupInode(peerInode).entry.peer == clientInode);
    client.reset();
    assert(lookupInode(clientInode).status == LookupStatus::Missing);

    FdGuard unconnected(socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
    assert(unconnected.isValid());
    const auto unpaired = lookupInode(inode(unconnected.get()));
    assert(unpaired.status == LookupStatus::Found && unpaired.entry.peer == 0);
    assert(lookupInode(static_cast<uint64_t>(UINT32_MAX) + 1).status == LookupStatus::Unavailable);

    const auto name = "td-diag-test-" + std::to_string(getpid());
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path + 1, name.data(), name.size());
    const auto len = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + name.size());
    const FdGuard listener(socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
    assert(listener.isValid());
    assert(bind(listener.get(), reinterpret_cast<const sockaddr*>(&addr), len) == 0);
    assert(listen(listener.get(), 1) == 0);
    assert(connect(unconnected.get(), reinterpret_cast<const sockaddr*>(&addr), len) == 0);
    const FdGuard accepted(accept4(listener.get(), nullptr, nullptr, SOCK_CLOEXEC));
    assert(accepted.isValid());
    const auto server = lookupInode(inode(accepted.get()));
    assert(server.status == LookupStatus::Found && server.entry.name == "@" + name);
    assert(server.entry.peer == inode(unconnected.get()));
}

void testCompleteDump() {
    DumpBuilder builder;
    builder.addDiag(10, 20, std::string("/tmp/wayland-1\0\0", 17));
    builder.addDiag(30, 0, std::string("\0/tmp/wayland-1", 15));
    builder.addDone(0);
    std::unordered_map<uint64_t, Entry> result;
    ParseState state;
    assert(td::unixdiag::parseDatagram(builder.bytes.data(), builder.bytes.size(), result, state));
    assert(state.stop);
    assert(state.complete);
    assert(!state.interrupted);
    assert(result.size() == 2);
    assert(result.at(10).peer == 20);
    assert(result.at(10).name == "/tmp/wayland-1");
    assert(result.at(30).peer == 0);
    assert(result.at(30).name == "@/tmp/wayland-1");
}

void testInterruptedDump() {
    DumpBuilder builder;
    builder.addDiag(10, 20, "/tmp/wayland-1");
    builder.addDone(0, NLM_F_DUMP_INTR);
    std::unordered_map<uint64_t, Entry> result;
    ParseState state;
    assert(td::unixdiag::parseDatagram(builder.bytes.data(), builder.bytes.size(), result, state));
    assert(state.complete);
    assert(state.interrupted);
    assert(!(state.complete && !state.interrupted));
}

void testDoneErrorStatus() {
    DumpBuilder builder;
    builder.addDiag(10, 20, "/tmp/wayland-1");
    builder.addDone(-1);
    std::unordered_map<uint64_t, Entry> result;
    ParseState state;
    assert(td::unixdiag::parseDatagram(builder.bytes.data(), builder.bytes.size(), result, state));
    assert(state.stop);
    assert(!state.complete);
}

void testTruncatedDatagram() {
    DumpBuilder builder;
    builder.addDiag(10, 20, "/tmp/wayland-1");
    builder.addDone(0);
    builder.bytes.resize(builder.bytes.size() - 2);
    std::unordered_map<uint64_t, Entry> result;
    ParseState state;
    assert(!td::unixdiag::parseDatagram(builder.bytes.data(), builder.bytes.size(), result, state));
    assert(!state.complete);
}

void testErrorMessage() {
    DumpBuilder builder;
    builder.addError(-EPERM);
    std::unordered_map<uint64_t, Entry> result;
    ParseState state;
    assert(td::unixdiag::parseDatagram(builder.bytes.data(), builder.bytes.size(), result, state));
    assert(state.stop);
    assert(!state.complete);
}

void testMultiDatagram() {
    DumpBuilder first;
    first.addDiag(10, 20, "/tmp/wayland-1");
    DumpBuilder second;
    second.addDone(0);
    std::unordered_map<uint64_t, Entry> result;
    ParseState state;
    assert(td::unixdiag::parseDatagram(first.bytes.data(), first.bytes.size(), result, state));
    assert(!state.stop);
    assert(!state.complete);
    assert(td::unixdiag::parseDatagram(second.bytes.data(), second.bytes.size(), result, state));
    assert(state.stop);
    assert(state.complete);
    assert(result.size() == 1);
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::strcmp(argv[1], "--lookup") == 0) {
        if (const int status = td::test::checkSockDiag(); status != 0)
            return status;
        testExactLookup();
        return 0;
    }
    assert(argc == 1);
    testCompleteDump();
    testInterruptedDump();
    testDoneErrorStatus();
    testTruncatedDatagram();
    testErrorMessage();
    testMultiDatagram();
    return 0;
}
