/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "sockmap-transport.hpp"

#include <array>
#include <cerrno>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <linux/bpf.h>
#include <linux/filter.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <bpf/bpf.h>
#include <bpf/libbpf.h>

namespace td {
    namespace {
        // union bpf_attr is the kernel's syscall ABI; its members cannot be
        // replaced by a C++-friendly type.
        // NOLINTBEGIN(cppcoreguidelines-pro-type-union-access)

        int bpfCall(enum bpf_cmd command, union bpf_attr& attributes) {
            const int rc = static_cast<int>(::syscall(SYS_bpf, command, &attributes, sizeof(attributes)));
            return rc < 0 ? -errno : rc;
        }

        int createSockmap() {
            union bpf_attr attr{};
            attr.map_type    = BPF_MAP_TYPE_SOCKMAP;
            attr.key_size    = sizeof(uint32_t);
            attr.value_size  = sizeof(uint32_t);
            attr.max_entries = 1;
            return bpfCall(BPF_MAP_CREATE, attr);
        }

        int createSockhash() {
            union bpf_attr attr{};
            attr.map_type    = BPF_MAP_TYPE_SOCKHASH;
            attr.key_size    = sizeof(uint64_t);
            attr.value_size  = sizeof(uint64_t);
            attr.max_entries = 1024;
            return bpfCall(BPF_MAP_CREATE, attr);
        }

        int createActiveTargetMap() {
            union bpf_attr attr{};
            attr.map_type    = BPF_MAP_TYPE_ARRAY;
            attr.key_size    = sizeof(uint32_t);
            attr.value_size  = sizeof(uint64_t);
            attr.max_entries = 1;
            return bpfCall(BPF_MAP_CREATE, attr);
        }

        int createCounterMap() {
            union bpf_attr attr{};
            attr.map_type    = BPF_MAP_TYPE_PERCPU_ARRAY;
            attr.key_size    = sizeof(uint32_t);
            attr.value_size  = sizeof(uint64_t);
            attr.max_entries = 1;
            return bpfCall(BPF_MAP_CREATE, attr);
        }

        int mapSetSockmap(int mapFd, uint32_t slot, int socketFd) {
            union bpf_attr attr{};
            const auto     value = static_cast<uint32_t>(socketFd);
            attr.map_fd          = static_cast<uint32_t>(mapFd);
            attr.key             = reinterpret_cast<uint64_t>(&slot);
            attr.value           = reinterpret_cast<uint64_t>(&value);
            attr.flags           = BPF_ANY;
            return bpfCall(BPF_MAP_UPDATE_ELEM, attr);
        }

        int mapSetSockhash(int mapFd, uint64_t key, int socketFd) {
            union bpf_attr attr{};
            const auto     value = static_cast<uint64_t>(socketFd);
            attr.map_fd          = static_cast<uint32_t>(mapFd);
            attr.key             = reinterpret_cast<uint64_t>(&key);
            attr.value           = reinterpret_cast<uint64_t>(&value);
            attr.flags           = BPF_ANY;
            return bpfCall(BPF_MAP_UPDATE_ELEM, attr);
        }

        int mapSetArrayU64(int mapFd, uint32_t key, uint64_t value) {
            union bpf_attr attr{};
            attr.map_fd = static_cast<uint32_t>(mapFd);
            attr.key    = reinterpret_cast<uint64_t>(&key);
            attr.value  = reinterpret_cast<uint64_t>(&value);
            attr.flags  = BPF_ANY;
            return bpfCall(BPF_MAP_UPDATE_ELEM, attr);
        }

        bool mapLookupSockhash(int mapFd, uint64_t key, uint64_t& cookie) {
            return bpf_map_lookup_elem(mapFd, &key, &cookie) == 0;
        }

        void mapRemoveSockhash(int mapFd, uint64_t key) {
            if (mapFd >= 0)
                (void)bpf_map_delete_elem(mapFd, &key);
        }

        void mapRemoveSockmap(int mapFd) {
            if (mapFd < 0)
                return;
            const uint32_t slot = 0;
            (void)bpf_map_delete_elem(mapFd, &slot);
        }

        bpf_insn insn(__u8 code, __u8 dst, __u8 src, __s16 off, __s32 imm) {
            return bpf_insn{.code = code, .dst_reg = dst, .src_reg = src, .off = off, .imm = imm};
        }

        // Source-socket skbs are redirected to the SOCKHASH entry named by
        // active_target[0].  The target map holds a kernel socket reference;
        // no application FD is retained by the daemon.
        int loadRedirectProgram(int targetMapFd, int activeTargetMapFd, int counterMapFd) {
            constexpr __u8                 kLdMap   = static_cast<__u8>(BPF_LD | BPF_DW | BPF_IMM);
            constexpr __u8                 kMovK    = static_cast<__u8>(BPF_ALU64 | BPF_MOV | BPF_K);
            constexpr __u8                 kMovX    = static_cast<__u8>(BPF_ALU64 | BPF_MOV | BPF_X);
            constexpr __u8                 kAddK    = static_cast<__u8>(BPF_ALU64 | BPF_ADD | BPF_K);
            constexpr __u8                 kJeqK    = static_cast<__u8>(BPF_JMP | BPF_JEQ | BPF_K);
            constexpr __u8                 kJneK    = static_cast<__u8>(BPF_JMP | BPF_JNE | BPF_K);
            constexpr __u8                 kCall    = static_cast<__u8>(BPF_JMP | BPF_CALL);
            constexpr __u8                 kExit    = static_cast<__u8>(BPF_JMP | BPF_EXIT);
            constexpr __u8                 kStW     = static_cast<__u8>(BPF_ST | BPF_MEM | BPF_W);
            constexpr __u8                 kLdxDw   = static_cast<__u8>(BPF_LDX | BPF_MEM | BPF_DW);
            constexpr __u8                 kStxDw   = static_cast<__u8>(BPF_STX | BPF_MEM | BPF_DW);
            constexpr __s32                kSkDrop  = 0;
            constexpr __s32                kIngress = static_cast<__s32>(BPF_F_INGRESS);
            const std::array<bpf_insn, 33> insns{
                {
                    insn(kMovX, BPF_REG_7, BPF_REG_1, 0, 0),                          // 0: save ctx
                    insn(kLdMap, BPF_REG_1, BPF_PSEUDO_MAP_FD, 0, activeTargetMapFd), // 1
                    insn(0, 0, 0, 0, 0),                                              // 2
                    insn(kMovX, BPF_REG_2, BPF_REG_10, 0, 0),                         // 3
                    insn(kAddK, BPF_REG_2, 0, 0, -4),                                 // 4
                    insn(kStW, BPF_REG_10, 0, -4, 0),                                 // 5
                    insn(kCall, 0, 0, 0, BPF_FUNC_map_lookup_elem),                   // 6
                    insn(kJeqK, BPF_REG_0, 0, 11, 0),                                 // 7: fail at 19
                    insn(kLdxDw, BPF_REG_3, BPF_REG_0, 0, 0),                         // 8
                    insn(kStxDw, BPF_REG_10, BPF_REG_3, -16, 0),                      // 9
                    insn(kMovX, BPF_REG_1, BPF_REG_7, 0, 0),                          // 10
                    insn(kLdMap, BPF_REG_2, BPF_PSEUDO_MAP_FD, 0, targetMapFd),       // 11
                    insn(0, 0, 0, 0, 0),                                              // 12
                    insn(kMovX, BPF_REG_3, BPF_REG_10, 0, 0),                         // 13
                    insn(kAddK, BPF_REG_3, 0, 0, -16),                                // 14
                    insn(kMovK, BPF_REG_4, 0, 0, kIngress),                           // 15
                    insn(kCall, 0, 0, 0, BPF_FUNC_sk_redirect_hash),                  // 16
                    insn(kMovX, BPF_REG_6, BPF_REG_0, 0, 0),                          // 17
                    insn(kJneK, BPF_REG_0, 0, 12, 0),                                 // 18: success -> 31
                    insn(kMovK, BPF_REG_6, 0, 0, kSkDrop),                            // 19: fail
                    insn(kLdMap, BPF_REG_1, BPF_PSEUDO_MAP_FD, 0, counterMapFd),      // 20
                    insn(0, 0, 0, 0, 0),                                              // 21
                    insn(kMovX, BPF_REG_2, BPF_REG_10, 0, 0),                         // 22
                    insn(kAddK, BPF_REG_2, 0, 0, -4),                                 // 23
                    insn(kStW, BPF_REG_10, 0, -4, 0),                                 // 24
                    insn(kMovK, BPF_REG_3, 0, 0, 1),                                  // 25
                    insn(kCall, 0, 0, 0, BPF_FUNC_map_lookup_elem),                   // 26
                    insn(kJeqK, BPF_REG_0, 0, 4, 0),                                  // 27: exit at 32
                    insn(kLdxDw, BPF_REG_1, BPF_REG_0, 0, 0),                         // 28
                    insn(kAddK, BPF_REG_1, 0, 0, 1),                                  // 29
                    insn(kStxDw, BPF_REG_0, BPF_REG_1, 0, 0),                         // 30
                    insn(kMovX, BPF_REG_0, BPF_REG_6, 0, 0),                          // 31
                    insn(kExit, 0, 0, 0, 0),                                          // 32
                },
            };
            const std::array<char, 4> license{'G', 'P', 'L', '\0'};
            union bpf_attr            attr{};
            attr.prog_type            = BPF_PROG_TYPE_SK_SKB;
            attr.expected_attach_type = BPF_SK_SKB_VERDICT;
            attr.insn_cnt             = insns.size();
            attr.insns                = reinterpret_cast<uint64_t>(insns.data());
            attr.license              = reinterpret_cast<uint64_t>(license.data());
            return bpfCall(BPF_PROG_LOAD, attr);
        }

        int attachVerdict(int sourceMapFd, int programFd) {
            union bpf_attr attr{};
            attr.target_fd     = static_cast<uint32_t>(sourceMapFd);
            attr.attach_bpf_fd = static_cast<uint32_t>(programFd);
            attr.attach_type   = BPF_SK_SKB_VERDICT;
            return bpfCall(BPF_PROG_ATTACH, attr);
        }

        bool unixStreamSocket(int fd) {
            int       type   = 0;
            socklen_t length = sizeof(type);
            if (getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &length) < 0 || type != SOCK_STREAM)
                return false;
            sockaddr_storage addr{};
            length = sizeof(addr);
            return getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &length) == 0 && addr.ss_family == AF_UNIX;
        }

        // NOLINTEND(cppcoreguidelines-pro-type-union-access)
    } // namespace

    EbpfSockmapTransport::~EbpfSockmapTransport() { shutdown(); }

    void EbpfSockmapTransport::shutdown() {
        std::scoped_lock lock(mutex_);
        resetLocked();
    }

    void EbpfSockmapTransport::resetLocked() {
        ready_     = false;
        activeKey_ = 0;
        mapRemoveSockmap(sourceMap_.get());
        sourceTx_.reset();
        sourceRx_.reset();
        program_.reset();
        counterMap_.reset();
        activeTargetMap_.reset();
        targetMap_.reset();
        sourceMap_.reset();
    }

    int EbpfSockmapTransport::initialize() {
        std::scoped_lock lock(mutex_);
        if (ready_)
            return 0;
        resetLocked();
        const int source = createSockmap();
        if (source < 0)
            return source;
        sourceMap_.reset(source);
        const int target = createSockhash();
        if (target < 0) {
            resetLocked();
            return target;
        }
        targetMap_.reset(target);
        const int active = createActiveTargetMap();
        if (active < 0) {
            resetLocked();
            return active;
        }
        activeTargetMap_.reset(active);
        const int counter = createCounterMap();
        if (counter < 0) {
            resetLocked();
            return counter;
        }
        counterMap_.reset(counter);
        const int prog = loadRedirectProgram(targetMap_.get(), activeTargetMap_.get(), counterMap_.get());
        if (prog < 0) {
            resetLocked();
            return prog;
        }
        program_.reset(prog);
        int rc = attachVerdict(sourceMap_.get(), program_.get());
        if (rc < 0) {
            resetLocked();
            return rc;
        }
        std::array<int, 2> sv{-1, -1};
        if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv.data()) < 0) {
            rc = -errno;
            resetLocked();
            return rc;
        }
        sourceRx_.reset(sv[0]);
        sourceTx_.reset(sv[1]);
        rc = mapSetSockmap(sourceMap_.get(), 0, sourceRx_.get());
        if (rc < 0) {
            resetLocked();
            return rc;
        }
        rc = mapSetArrayU64(activeTargetMap_.get(), 0, 0);
        if (rc < 0) {
            resetLocked();
            return rc;
        }
        ready_ = true;
        return 0;
    }

    int EbpfSockmapTransport::registerSocket(int fd, uint64_t key) {
        if (fd < 0 || key == 0U)
            return -EINVAL;
        std::scoped_lock lock(mutex_);
        if (!ready_)
            return -ENOTCONN;
        if (!unixStreamSocket(fd))
            return -EPROTOTYPE;
        return mapSetSockhash(targetMap_.get(), key, fd);
    }

    void EbpfSockmapTransport::unregisterSocket(uint64_t key) {
        if (key == 0U)
            return;
        std::scoped_lock lock(mutex_);
        if (!ready_)
            return;
        mapRemoveSockhash(targetMap_.get(), key);
        if (activeKey_ == key) {
            activeKey_ = 0;
            (void)mapSetArrayU64(activeTargetMap_.get(), 0, 0);
        }
    }

    int EbpfSockmapTransport::setTargetKey(uint64_t key) {
        std::scoped_lock lock(mutex_);
        if (!ready_)
            return -ENOTCONN;
        activeKey_ = key;
        return mapSetArrayU64(activeTargetMap_.get(), 0, key);
    }

    int EbpfSockmapTransport::redirectFailures() {
        std::scoped_lock lock(mutex_);
        if (!counterMap_.isValid())
            return -ENOTCONN;
        const int cpus = libbpf_num_possible_cpus();
        if (cpus <= 0)
            return -EINVAL;
        std::vector<uint64_t> values(static_cast<size_t>(cpus), 0);
        const uint32_t        key = 0;
        if (bpf_map_lookup_elem(counterMap_.get(), &key, values.data()) != 0)
            return -errno;
        uint64_t total = 0;
        for (const uint64_t v : values)
            total += v;
        return total > static_cast<uint64_t>(INT_MAX) ? INT_MAX : static_cast<int>(total);
    }

    int EbpfSockmapTransport::emitBytes(const void* bytes, size_t length) {
        if (bytes == nullptr || (length == 0U) || length > SSIZE_MAX)
            return -EINVAL;
        std::scoped_lock lock(mutex_);
        if (!ready_)
            return -ENOTCONN;
        const auto* ptr  = static_cast<const char*>(bytes);
        size_t      sent = 0;
        while (sent < length) {
            const ssize_t n = ::send(sourceTx_.get(), ptr + sent, length - sent, MSG_NOSIGNAL); // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0)
                return n == 0 ? -EPIPE : -errno;
            sent += static_cast<size_t>(n);
        }
        return 0;
    }

    int EbpfSockmapTransport::emitWaylandTap(uint32_t keyboardId, uint32_t serial, uint32_t timeMs, uint32_t evdevKey) {
        if (keyboardId == 0 || serial == 0)
            return -EINVAL;
        std::array<unsigned char, 2 * kWaylandKeyEventBytes> events{};
        std::array<unsigned char, kWaylandKeyEventBytes>     press{};
        std::array<unsigned char, kWaylandKeyEventBytes>     release{};
        encodeWaylandKeyEvent(keyboardId, serial, timeMs, evdevKey, true, press);
        encodeWaylandKeyEvent(keyboardId, serial, timeMs, evdevKey, false, release);
        std::memcpy(events.data(), press.data(), press.size());
        std::memcpy(events.data() + press.size(), release.data(), release.size()); // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
        return emitBytes(events.data(), events.size());
    }

    int EbpfSockmapTransport::emitRawKey(uint32_t keyboardId, uint32_t serial, uint32_t timeMs, uint32_t keycode, bool pressed) {
        if (keyboardId == 0 || serial == 0)
            return -EINVAL;
        std::array<unsigned char, kWaylandKeyEventBytes> event{};
        encodeWaylandKeyEvent(keyboardId, serial, timeMs, keycode, pressed, event);
        return emitBytes(event.data(), event.size());
    }

    void EbpfSockmapTransport::encodeWaylandModifiers(uint32_t keyboardId, uint32_t serial, uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group,
                                                       unsigned char* out) {
        constexpr uint32_t            kModifiersOpcode = 4;
        constexpr uint32_t            kModifiersSize   = 28;
        const std::array<uint32_t, 7> words{keyboardId, (kModifiersSize << 16U) | kModifiersOpcode, serial, depressed, latched, locked, group};
        std::memcpy(out, words.data(), sizeof(words));
    }

    int EbpfSockmapTransport::emitModifiers(uint32_t keyboardId, uint32_t serial, uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group) {
        if (keyboardId == 0 || serial == 0)
            return -EINVAL;
        std::array<unsigned char, 28> bytes{};
        encodeWaylandModifiers(keyboardId, serial, depressed, latched, locked, group, bytes.data());
        return emitBytes(bytes.data(), bytes.size());
    }

    void EbpfSockmapTransport::clearTarget() {
        std::scoped_lock lock(mutex_);
        activeKey_ = 0;
        if (ready_ && activeTargetMap_.isValid())
            (void)mapSetArrayU64(activeTargetMap_.get(), 0, 0);
    }

    bool EbpfSockmapTransport::hasActiveTarget() {
        std::scoped_lock lock(mutex_);
        return activeKey_ != 0U;
    }

    bool EbpfSockmapTransport::targetAlive() {
        std::scoped_lock lock(mutex_);
        if (!ready_ || activeKey_ == 0U || !targetMap_.isValid())
            return false;
        uint64_t cookie = 0;
        return mapLookupSockhash(targetMap_.get(), activeKey_, cookie);
    }

} // namespace td
