/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <fcntl.h>
#include <initializer_list>
#include <linux/audit.h>
#include <linux/bpf.h>
#include <linux/filter.h>
#include <linux/memfd.h>
#include <linux/seccomp.h>
#include <linux/sock_diag.h>
#include <linux/netlink.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <vector>

namespace td {

inline bool lockRuntimeSyscalls(pid_t fdWorker) {
#if defined(__x86_64__) && !defined(__ILP32__)
    constexpr uint32_t arch = AUDIT_ARCH_X86_64;
#elif defined(__aarch64__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    constexpr uint32_t arch = AUDIT_ARCH_AARCH64;
#elif defined(__riscv) && __riscv_xlen == 64
    constexpr uint32_t arch = AUDIT_ARCH_RISCV64;
#else
    errno = ENOTSUP;
    return false;
#endif
#if (defined(__x86_64__) && !defined(__ILP32__)) || \
    (defined(__aarch64__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__) || \
    (defined(__riscv) && __riscv_xlen == 64)
    constexpr uint32_t allow = SECCOMP_RET_ALLOW;
    constexpr uint32_t deny = SECCOMP_RET_ERRNO | EPERM;
    constexpr uint32_t nrOffset = offsetof(seccomp_data, nr);
    const auto argOffset = [](unsigned i) {
        return static_cast<uint32_t>(offsetof(seccomp_data, args) + i * sizeof(uint64_t));
    };
    std::vector<sock_filter> code{
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, arch)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, arch, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, nrOffset),
    };
    constexpr uint32_t ordinary[] = {
        // IPC, local display I/O, procfs/XKB reads and heap/thread teardown.
        // Keymap buffers received from Wayland use positioned read so we
        // never alter a file offset shared with the compositor.
        SYS_read, SYS_write, SYS_readv, SYS_writev, SYS_pread64, SYS_pwrite64, SYS_lseek,
        SYS_close, SYS_fstat, SYS_newfstatat, SYS_getdents64, SYS_readlinkat,
        SYS_faccessat,
        SYS_connect, SYS_getsockname, SYS_getpeername, SYS_getsockopt,
        SYS_sendto, SYS_recvfrom, SYS_sendmsg, SYS_recvmsg,
        SYS_ppoll, SYS_epoll_pwait, SYS_mmap, SYS_munmap, SYS_mprotect,
        SYS_mremap, SYS_brk, SYS_madvise, SYS_ftruncate, SYS_futex,
        SYS_clock_gettime, SYS_clock_nanosleep, SYS_rt_sigprocmask, SYS_rt_sigreturn,
        SYS_set_robust_list, SYS_getpid, SYS_getuid, SYS_geteuid, SYS_getgid, SYS_getegid,
        SYS_exit, SYS_exit_group,
#ifdef SYS_access
        SYS_access,
#endif
#ifdef SYS_faccessat2
        SYS_faccessat2,
#endif
#ifdef SYS_readlink
        SYS_readlink,
#endif
#ifdef SYS_stat
        SYS_stat,
#endif
#ifdef SYS_lstat
        SYS_lstat,
#endif
#ifdef SYS_poll
        SYS_poll,
#endif
#ifdef SYS_epoll_wait
        SYS_epoll_wait,
#endif
#ifdef SYS_rseq
        SYS_rseq,
#endif
    };
    for (const auto nr : ordinary) {
        code.push_back(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, nr, 0, 1));
        code.push_back(BPF_STMT(BPF_RET | BPF_K, allow));
    }

    // A syscall can have multiple allowed argument combinations. On mismatch,
    // reload the syscall number and continue with the next rule.
    struct Arg { unsigned index; uint32_t mask; uint32_t value; };
    const auto rule = [&](uint32_t nr, std::initializer_list<Arg> args) {
        const auto span = static_cast<uint8_t>(args.size() * 3 + 1);
        code.push_back(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, nr, 0, static_cast<uint8_t>(span + 1)));
        uint8_t skip = span;
        for (const auto& arg : args) {
            code.push_back(BPF_STMT(BPF_LD | BPF_W | BPF_ABS, argOffset(arg.index)));
            code.push_back(BPF_STMT(BPF_ALU | BPF_AND | BPF_K, arg.mask));
            skip -= 3;
            code.push_back(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, arg.value, 0, skip));
        }
        code.push_back(BPF_STMT(BPF_RET | BPF_K, allow));
        code.push_back(BPF_STMT(BPF_LD | BPF_W | BPF_ABS, nrOffset));
    };
    constexpr uint32_t all = UINT32_MAX;
    for (const auto cmd : {BPF_MAP_LOOKUP_ELEM, BPF_MAP_UPDATE_ELEM,
                           BPF_MAP_DELETE_ELEM, BPF_MAP_GET_NEXT_KEY})
        rule(SYS_bpf, {{0, all, static_cast<uint32_t>(cmd)}});
    constexpr uint32_t writableOpen = O_ACCMODE | O_CREAT | O_EXCL | O_TRUNC |
                                      O_APPEND | (O_TMPFILE & ~O_DIRECTORY);
    rule(SYS_openat, {{2, writableOpen, 0}});
    constexpr uint32_t socketType = ~(uint32_t(SOCK_CLOEXEC) | uint32_t(SOCK_NONBLOCK));
    rule(SYS_socket, {{0, all, AF_UNIX}, {1, socketType, SOCK_STREAM}, {2, all, 0}});
    rule(SYS_socket, {{0, all, AF_NETLINK}, {1, socketType, SOCK_DGRAM},
                      {2, all, NETLINK_SOCK_DIAG}});
    for (const auto cmd : {F_DUPFD_CLOEXEC, F_GETFD, F_SETFD, F_GETFL, F_SETFL})
        rule(SYS_fcntl, {{1, all, static_cast<uint32_t>(cmd)}});
    rule(SYS_memfd_create, {{1, all, MFD_CLOEXEC}});
    rule(SYS_pidfd_open, {{1, all, 0}});
    if (fdWorker > 0) {
        const auto pid = static_cast<uint32_t>(fdWorker);
        rule(SYS_kill, {{0, all, pid}, {1, all, SIGKILL}});
        rule(SYS_wait4, {{0, all, pid}, {2, all, 0}});
    }
    code.push_back(BPF_STMT(BPF_RET | BPF_K, deny));
    struct sock_fprog filter{.len = static_cast<unsigned short>(code.size()), .filter = code.data()};
    const long result = syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, SECCOMP_FILTER_FLAG_TSYNC, &filter);
    if (result > 0)
        errno = EBUSY; // TSYNC returns the first TID it could not synchronize.
    return result == 0;
#endif
}

} // namespace td
