/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "backend.hpp"
#include "device.hpp"
#include "ebpf/ipc-bootstrap.hpp"
#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <new>
#include <signal.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>
#include <utility>
namespace td::uinput {
namespace {
ipc::Fd portableFd(int fd) { return ipc::Fd(fd < 0 ? -1 : fcntl(fd, F_DUPFD_CLOEXEC, 10)); }
} // namespace
Backend::Backend() = default;
Backend::~Backend() { stop(); }
void Backend::setRoutes(Codec codec, Routes routes) {
    const auto index = static_cast<size_t>(codec);
    if (index >= TD_CODEC_COUNT)
        return;
    std::scoped_lock lock(mutex_);
    routes_[index] = std::move(routes);
    bool any = false;
    for (const auto& entry : routes_)
        if (!entry.empty()) {
            any = true;
            break;
        }
    if (!any) {
        stop();
        startAttempted_ = false;
    } else if (!startAttempted_)
        start();
}
void Backend::clearRoutes() {
    std::scoped_lock lock(mutex_);
    for (auto& entry : routes_)
        entry.clear();
    stop();
    startAttempted_ = false;
}
void Backend::start() {
    std::scoped_lock lock(mutex_);
    bool any = false;
    for (const auto& entry : routes_)
        if (!entry.empty()) {
            any = true;
            break;
        }
    if (region_ || startAttempted_ || !any)
        return;
    startAttempted_ = true;
    const ipc::Fd device(open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW));
    const int openError = device.get() < 0 ? errno : 0;
    const bool useLauncher = (openError == EACCES || openError == EPERM) &&
                             getxattr(TD_UINPUT_DAEMON_PATH, "security.capability", nullptr, 0) > 0;
    if (openError && !useLauncher)
        return;
    const ipc::Fd mem(ipc::createRegion(sizeof(Region)));
    if (mem.get() < 0)
        return;
    auto* writeable =
        mmap(nullptr, sizeof(Region), PROT_READ | PROT_WRITE, MAP_SHARED, mem.get(), 0);
    if (writeable == MAP_FAILED)
        return;
    region_ = new (writeable) Region{};
    auto childMem = portableFd(mem.get());
    auto childDevice = portableFd(device.get());
    if (childMem.get() < 0 || (!useLauncher && childDevice.get() < 0)) {
        stop();
        return;
    }
    const int memSource = childMem.get(), inputSource = childDevice.get();
    char executable[] = TD_UINPUT_DAEMON_PATH;
    char option[] = "--open-device";
    char* const args[]{executable, useLauncher ? option : nullptr, nullptr};
    char* const env[]{nullptr};
    child_ = fork();
    if (child_ < 0) {
        stop();
        return;
    }
    if (child_ == 0) {
        if (dup2(memSource, shmFd) != shmFd ||
            (!useLauncher && (dup2(inputSource, inputFd) != inputFd ||
                              syscall(SYS_prctl, PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0)))
            _exit(126);
        execve(executable, args, env);
        _exit(127);
    }
    const timespec setupBudget{0, 150000000};
    if (state(*region_) == State::Starting)
        wait(*region_, State::Starting, &setupBudget);
    if (state(*region_) != State::Idle)
        stop();
}
void Backend::stop() {
    std::scoped_lock lock(mutex_);
    if (region_) {
        setState(*region_, State::Stop);
        munmap(region_, sizeof(Region));
        region_ = nullptr;
    }
    if (child_ > 0) {
        int status = 0;
        pid_t result;
        do {
            result = waitpid(child_, &status, WNOHANG);
        } while (result < 0 && errno == EINTR);
        if (result == 0) {
            kill(child_, SIGTERM);
            while (waitpid(child_, &status, 0) < 0 && errno == EINTR) {
            }
        }
        child_ = -1;
    }
}
bool Backend::available(Codec codec) {
    const auto index = static_cast<size_t>(codec);
    if (index >= TD_CODEC_COUNT)
        return false;
    std::scoped_lock lock(mutex_);
    if (routes_[index].empty() || !region_ || child_ <= 0)
        return false;
    if (waitpid(child_, nullptr, WNOHANG) == child_) {
        child_ = -1;
        stop();
        return false;
    }
    return state(*region_) == State::Idle;
}
bool Backend::matchesPhysicalPress(char32_t cp, uint32_t code, bool shift, Codec codec) const {
    const auto index = static_cast<size_t>(codec);
    if (index >= TD_CODEC_COUNT)
        return false;
    std::scoped_lock lock(mutex_);
    return td::uinput::matchesPhysicalPress(routes_[index], cp, code, shift);
}
Result Backend::submit(unsigned erase, std::u32string_view text, std::vector<uint16_t>& echo,
                       Codec codec) {
    const auto index = static_cast<size_t>(codec);
    std::scoped_lock lock(mutex_);
    if (index >= TD_CODEC_COUNT || !available(codec) || erase > maxErase || text.size() > maxKeys)
        return Result::Rejected;
    const auto& routes = routes_[index];
    echo.assign(erase, KEY_BACKSPACE);
    for (size_t i = 0; i < text.size(); ++i) {
        const auto pos = routes.find(text[i]);
        if (pos == routes.end()) {
            echo.clear();
            return Result::Rejected;
        }
        region_->keys[i] = pos->second;
        echo.push_back(pos->second.key);
    }
    region_->erase = erase;
    region_->count = static_cast<uint32_t>(text.size());
    setState(*region_, State::Request);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(30);
    for (;;) {
        const auto current = state(*region_);
        if (current == State::Done) {
            const auto result = static_cast<Result>(region_->result);
            if (result != Result::Success)
                echo.clear();
            if (result == Result::Uncertain)
                stop();
            else
                setState(*region_, State::Idle);
            return result;
        }
        const auto remaining = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                   deadline - std::chrono::steady_clock::now())
                                   .count();
        if (remaining <= 0) {
            const bool cancelled = claim(*region_, State::Request, State::Stop);
            echo.clear();
            stop();
            return cancelled ? Result::Rejected : Result::Uncertain;
        }
        const timespec interval{0, static_cast<long>(remaining)};
        wait(*region_, current, &interval);
    }
}
} // namespace td::uinput
