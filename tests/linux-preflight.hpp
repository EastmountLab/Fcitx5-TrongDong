/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <linux/capability.h>
#include <linux/filter.h>
#include <linux/futex.h>
#include <linux/netlink.h>
#include <linux/seccomp.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

namespace td::test {
inline constexpr int skip = 77;

inline int unavailable(const char* feature, int error, bool unsupportedEINVAL = false) {
    const bool absent = error == ENOSYS || error == EPROTONOSUPPORT || error == EAFNOSUPPORT ||
                        error == ENOPROTOOPT || error == EOPNOTSUPP || error == EPERM ||
                        error == EACCES || (error == EINVAL && unsupportedEINVAL);
    std::fprintf(stderr, "%s: %s: %s\n", absent ? "SKIP" : "FAIL", feature, std::strerror(error));
    return absent ? skip : 1;
}

inline int checkSocket(int family, int type, int protocol, const char* feature) {
    const int fd = socket(family, type | SOCK_CLOEXEC, protocol);
    if (fd < 0)
        return unavailable(feature, errno);
    close(fd);
    return 0;
}

inline int checkSockDiag() {
    return checkSocket(AF_NETLINK, SOCK_DGRAM, NETLINK_SOCK_DIAG, "NETLINK_SOCK_DIAG");
}

inline int checkMemfd() {
    const int fd = memfd_create("td-test-probe", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0)
        return unavailable("memfd_create with sealing", errno, true);
    const int result = fcntl(fd, F_ADD_SEALS, F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL);
    const int error = errno;
    close(fd);
    return result == 0 ? 0 : unavailable("memfd seals", error, true);
}

inline int checkProcExe() {
    if (access("/proc/self/exe", X_OK) == 0)
        return 0;
    if (errno == ENOENT) {
        std::fputs("SKIP: /proc/self/exe is unavailable\n", stderr);
        return skip;
    }
    return unavailable("/proc/self/exe", errno);
}

inline int checkMockDaemon() {
    if (const int status = checkProcExe(); status != 0)
        return status;
    if (const int status = checkSocket(AF_UNIX, SOCK_SEQPACKET, 0, "Unix SOCK_SEQPACKET"); status != 0)
        return status;
    if (const int status = checkMemfd(); status != 0)
        return status;
    alignas(4) int word = 0;
    if (syscall(SYS_futex, &word, FUTEX_WAKE, 1, nullptr, nullptr, 0) < 0)
        return unavailable("futex wake", errno);
    return 0;
}

inline int inProbeChild(int (*probe)()) {
    const pid_t pid = fork();
    if (pid < 0)
        return unavailable("fork for kernel preflight", errno);
    if (pid == 0)
        _exit(probe());
    int status = 0;
    pid_t exited;
    do {
        exited = waitpid(pid, &status, 0);
    } while (exited < 0 && errno == EINTR);
    if (exited != pid || !WIFEXITED(status)) {
        std::fputs("FAIL: kernel preflight child did not exit normally\n", stderr);
        return 1;
    }
    return WEXITSTATUS(status);
}

inline int checkCapabilityApi() {
    return inProbeChild(+[] {
        __user_cap_header_struct header{.version = _LINUX_CAPABILITY_VERSION_3, .pid = 0};
        __user_cap_data_struct caps[2]{};
        if (syscall(SYS_capget, &header, caps) != 0)
            return unavailable("capget of self", errno);
        if (syscall(SYS_capset, &header, caps) != 0)
            return unavailable("unchanged capset of self", errno);
        if (prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_CLEAR_ALL, 0L, 0L, 0L) != 0)
            return unavailable("ambient capabilities", errno, true);
        if (prctl(PR_SET_NO_NEW_PRIVS, 1L, 0L, 0L, 0L) != 0)
            return unavailable("no_new_privs", errno, true);
        return 0;
    });
}

inline int checkSeccompIntegration() {
    // Probe the kernel API with a constant, valid filter, never the filter
    // under test. Privilege drops and filter installation stay in the child.
    const int seccomp = inProbeChild(+[] {
        if (prctl(PR_SET_NO_NEW_PRIVS, 1L, 0L, 0L, 0L) != 0)
            return unavailable("no_new_privs", errno, true);
        sock_filter allow[] = {BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW)};
        sock_fprog program{.len = 1, .filter = allow};
        const long result = syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER,
                                    SECCOMP_FILTER_FLAG_TSYNC, &program);
        if (result < 0)
            return unavailable("seccomp filter with TSYNC", errno, true);
        if (result != 0) {
            std::fputs("FAIL: seccomp preflight could not synchronize threads\n", stderr);
            return 1;
        }
        return 0;
    });
    if (seccomp != 0)
        return seccomp;
    if (const int status = checkSockDiag(); status != 0)
        return status;
    if (const int status = checkMemfd(); status != 0)
        return status;
    const int pidfd = static_cast<int>(syscall(SYS_pidfd_open, getpid(), 0));
    if (pidfd < 0)
        return unavailable("pidfd_open of self", errno);
    close(pidfd);
    return 0;
}
} // namespace td::test
