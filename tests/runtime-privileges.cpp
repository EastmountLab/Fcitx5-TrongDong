/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "runtime-privileges.hpp"
#include "linux-preflight.hpp"
#include "runtime-seccomp.hpp"
#include "keymap.hpp"
#include "ipc-bootstrap.hpp"
#include <atomic>
#include <cassert>
#include <cstring>
#include <sys/epoll.h>
#include <sys/wait.h>
#include <thread>

namespace {
void assertRuntimePrivileges() {
    __user_cap_header_struct header{.version = _LINUX_CAPABILITY_VERSION_3, .pid = 0};
    __user_cap_data_struct data[2]{};
    assert(syscall(SYS_capget, &header, data) == 0);
    for (const auto& caps : data) {
        assert(caps.effective == 0 && caps.permitted == 0 && caps.inheritable == 0);
    }
    assert(prctl(PR_GET_NO_NEW_PRIVS, 0L, 0L, 0L, 0L) == 1);
    for (int cap = 0; cap <= CAP_LAST_CAP; ++cap)
        assert(prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_IS_SET, cap, 0L, 0L) == 0);
}
} // namespace

int main(int argc, char** argv) {
    const bool seccomp = argc == 2 && std::strcmp(argv[1], "--seccomp") == 0;
    assert(argc == 1 || seccomp);
    if (const int status = td::test::checkCapabilityApi(); status != 0)
        return status;
    if (seccomp) {
        if (const int status = td::test::checkSeccompIntegration(); status != 0)
            return status;
    }
    int fds[2]{};
    assert(pipe(fds) == 0);
    assert(td::limitSetupCapabilities());
    __user_cap_header_struct header{.version = _LINUX_CAPABILITY_VERSION_3, .pid = 0};
    __user_cap_data_struct setup[2]{};
    assert(syscall(SYS_capget, &header, setup) == 0);
    constexpr uint64_t allowed = (uint64_t{1} << CAP_BPF) | (uint64_t{1} << CAP_PERFMON) |
                                 (uint64_t{1} << CAP_NET_ADMIN);
    for (unsigned i = 0; i < 2; ++i) {
        const auto bits = static_cast<uint32_t>(allowed >> (i * 32));
        assert((setup[i].effective & ~bits) == 0 && (setup[i].permitted & ~bits) == 0);
        assert(setup[i].inheritable == 0);
    }
    assert(td::dropRuntimePrivileges());
    assertRuntimePrivileges();
    std::thread worker([&] {
        assertRuntimePrivileges();
        assert(write(fds[1], "a", 1) == 1);
    });
    worker.join();
    char value = 0;
    assert(read(fds[0], &value, 1) == 1 && value == 'a');
    assert(close(fds[0]) == 0);
    assert(close(fds[1]) == 0);
    if (!seccomp)
        return 0;

    int ipc[2]{};
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, ipc) == 0);
    const int region = td::ipc::createRegion(4096);
    assert(region >= 0);
    const pid_t parent = getpid();
    const pid_t child = fork();
    assert(child >= 0);
    if (child == 0) {
        if (prctl(PR_SET_PDEATHSIG, SIGKILL) != 0 || getppid() != parent)
            _exit(1);
        for (;;)
            pause();
    }
    const int epollFd = epoll_create1(EPOLL_CLOEXEC);
    assert(epollFd >= 0);
    // The daemon loads its default keymap during source startup, before seccomp.
    assert(!td::generateDefaultKeymap().empty());
    constexpr int mapCommands[] = {
        BPF_MAP_LOOKUP_ELEM, BPF_MAP_UPDATE_ELEM, BPF_MAP_DELETE_ELEM, BPF_MAP_GET_NEXT_KEY,
    };
    const auto mapError = [](int command) {
        union bpf_attr attr{};
        attr.map_fd = UINT32_MAX;
        assert(syscall(SYS_bpf, command, &attr, sizeof(attr)) == -1);
        return errno;
    };
    int mapErrors[4]{};
    for (unsigned i = 0; i < 4; ++i)
        mapErrors[i] = mapError(mapCommands[i]);
    std::atomic<bool> locked{false};
    std::thread sibling([&] {
        locked.wait(false);
        assert(syscall(SYS_getppid) == -1 && errno == EPERM);
        assert(recv(ipc[1], &value, 1, 0) == 1 && value == 'b');
    });
    assert(td::lockRuntimeSyscalls(child));
    for (unsigned i = 0; i < 4; ++i)
        assert(mapError(mapCommands[i]) == mapErrors[i]);
    assert(td::ipc::sendRegion(ipc[0], region));
    const int delivered = td::ipc::receiveRegion(ipc[1]);
    assert(delivered >= 0 && close(delivered) == 0 && close(region) == 0);
    locked.store(true);
    locked.notify_one();
    assert(send(ipc[0], "b", 1, MSG_NOSIGNAL) == 1);
    sibling.join();

    epoll_event event{};
    assert(epoll_pwait(epollFd, &event, 1, 0, nullptr) == 0);
    const int proc = openat(AT_FDCWD, "/proc/self/status", O_RDONLY | O_CLOEXEC);
    assert(proc >= 0 && close(proc) == 0);
    const int local = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    const int diag = socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC, NETLINK_SOCK_DIAG);
    assert(local >= 0 && diag >= 0);
    assert(close(local) == 0 && close(diag) == 0);
    const int keymap = static_cast<int>(syscall(SYS_memfd_create, "td-test", MFD_CLOEXEC));
    assert(keymap >= 0 && ftruncate(keymap, 1) == 0);
    assert(pwrite(keymap, "x", 1, 0) == 1 && close(keymap) == 0);
    const int pidfd = static_cast<int>(syscall(SYS_pidfd_open, child, 0));
    assert(pidfd >= 0 && close(pidfd) == 0);

    assert(syscall(SYS_bpf, BPF_PROG_LOAD, nullptr, 0) == -1 && errno == EPERM);
    assert(syscall(SYS_bpf, BPF_MAP_CREATE, nullptr, 0) == -1 && errno == EPERM);
    assert(syscall(SYS_execve, nullptr, nullptr, nullptr) == -1 && errno == EPERM);
    assert(syscall(SYS_clone, 0, 0, 0, 0, 0) == -1 && errno == EPERM);
    assert(syscall(SYS_seccomp, 0, 0, nullptr) == -1 && errno == EPERM);
    assert(syscall(SYS_capset, nullptr, nullptr) == -1 && errno == EPERM);
    assert(syscall(SYS_pidfd_getfd, -1, -1, 0) == -1 && errno == EPERM);
    assert(openat(AT_FDCWD, "/dev/null", O_WRONLY) == -1 && errno == EPERM);
    assert(socket(AF_INET, SOCK_STREAM, 0) == -1 && errno == EPERM);
    assert(socket(AF_NETLINK, SOCK_DGRAM, NETLINK_ROUTE) == -1 && errno == EPERM);
    assert(syscall(SYS_memfd_create, "td-test", MFD_ALLOW_SEALING) == -1 && errno == EPERM);
    assert(kill(getpid(), 0) == -1 && errno == EPERM);
    assert(kill(child, SIGTERM) == -1 && errno == EPERM);
    assert(kill(child, SIGKILL) == 0);
    int status = 0;
    assert(waitpid(child, &status, 0) == child && WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
    return 0;
}
