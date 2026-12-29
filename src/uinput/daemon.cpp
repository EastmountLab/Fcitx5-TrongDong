/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "device.hpp"
#include "sandbox.hpp"
#include "daemon/launcher-auth.hpp"
#include "ebpf/ipc-bootstrap.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <climits>
#include <string_view>
#include <sys/mman.h>
#include <sys/resource.h>

namespace {
bool openAsLauncher(pid_t parent) {
    using namespace td::uinput;
    __user_cap_header_struct header{_LINUX_CAPABILITY_VERSION_3, 0};
    __user_cap_data_struct caps[2]{};
    if (!td::limitSetupCapabilities(uint64_t{1} << CAP_DAC_OVERRIDE) ||
        syscall(SYS_capget, &header, caps) != 0 ||
        !(caps[0].effective & (1U << CAP_DAC_OVERRIDE)) ||
        !td::ipc::trustedFcitxLauncher(parent, TD_UINPUT_FCITX_PATH))
        return false;
    td::ipc::Fd device(open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW));
    if (device.get() < 0 || getppid() != parent)
        return false;
    if (!td::dropRuntimePrivileges())
        return false;
    if (device.get() == inputFd) {
        // Keep this exact descriptor; the worker never opens another.
        (void)device.release();
        return true;
    }
    return dup2(device.get(), inputFd) == inputFd;
}

void closeUnneededFds() {
#ifdef SYS_close_range
    if (syscall(SYS_close_range, 5U, UINT_MAX, 0U) == 0)
        return;
#endif
    rlimit limit{};
    if (getrlimit(RLIMIT_NOFILE, &limit) == 0)
        for (rlim_t fd = 5; fd < std::min<rlim_t>(limit.rlim_cur, INT_MAX); ++fd)
            close(static_cast<int>(fd));
}
}

int main(int argc, char** argv) {
    using namespace td::uinput;
    const bool launch = argc == 2 && std::string_view(argv[1]) == "--open-device";
    const auto parent = getppid();
    if ((!launch && argc != 1) || parent <= 1 || prctl(PR_SET_PDEATHSIG, SIGTERM) != 0 ||
        getppid() != parent || !td::ipc::validRegion(shmFd, sizeof(Region)))
        return 1;
    if ((launch ? !openAsLauncher(parent) : !td::dropRuntimePrivileges()) ||
        prctl(PR_SET_DUMPABLE, 0) != 0)
        return 1;
    closeUnneededFds();
    auto* region = static_cast<Region*>(mmap(nullptr, sizeof(Region), PROT_READ | PROT_WRITE,
                                            MAP_SHARED, shmFd, 0));
    close(shmFd);
    if (region == MAP_FAILED)
        return 1;
    std::array<input_event, maxErase * 3 + maxKeys * 9> events;
    std::array<Chord, maxKeys> keys;
    if (!createKeyboard(inputFd) || !lockWorker()) {
        // Device setup is done before the filter below; never serve an
        // unconfined input writer.
        setState(*region, State::Failed);
        return 1;
    }
    setState(*region, State::Idle);
    for (;;) {
        auto current = state(*region);
        if (current == State::Stop)
            _exit(0);
        if (current != State::Request || !claim(*region, State::Request, State::Running)) {
            wait(*region, current);
            continue;
        }
        const auto count = region->count;
        const auto erase = region->erase;
        auto result = Result::Rejected;
        size_t used = 0;
        if (count <= maxKeys) {
            std::copy_n(region->keys, count, keys.begin());
            if (encodeBatch(erase, {keys.data(), count}, events, used)) {
                const auto size = used * sizeof(input_event);
                ssize_t written;
                do {
                    written = write(inputFd, events.data(), size);
                } while (written < 0 && errno == EINTR);
                result = written == static_cast<ssize_t>(size) ? Result::Success :
                         written < 0 && errno == EAGAIN ? Result::Rejected : Result::Uncertain;
            }
        }
        region->result = static_cast<uint32_t>(result);
        if (!claim(*region, State::Running, State::Done))
            _exit(0);
        (void)syscall(SYS_futex, &region->state, FUTEX_WAKE, 1, nullptr, nullptr, 0);
        if (result == Result::Uncertain)
            _exit(1);
    }
}
