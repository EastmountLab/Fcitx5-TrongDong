/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "client.hpp"
#include "device.hpp"
#include "ebpf/ipc-bootstrap.hpp"
#include "fcitx/log.hpp"

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <new>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <sys/xattr.h>

namespace td::uinput {
namespace {
ipc::Fd portableFd(int fd) { return ipc::Fd(fd < 0 ? -1 : fcntl(fd, F_DUPFD_CLOEXEC, 10)); }
}

Client::Client(fcitx::EventLoop& loop, std::function<void()> changed)
    : loop_(loop), changed_(std::move(changed)) {
    if (!monitor_.start())
        return;
    watch_ = loop_.addIOEvent(monitor_.fd(), fcitx::IOEventFlag::In,
        [this](fcitx::EventSourceIO* event, int, fcitx::IOEventFlags flags) {
            if (flags.testAny(fcitx::IOEventFlags{fcitx::IOEventFlag::Err, fcitx::IOEventFlag::Hup}) ||
                !monitor_.dispatch()) {
                compositorRoutes_.clear();
                fcitxRoutes_.clear();
                event->setEnabled(false);
                updateWorker();
            } else {
                refreshRoutes();
            }
            changed_();
            return true;
        });
    refreshRoutes();
}
Client::~Client() { stop(); }

void Client::refreshRoutes() {
    auto text = monitor_.take();
    const auto group = monitor_.group();
    if (!text && group == group_)
        return;
    if (text)
        keymap_ = std::move(*text);
    group_ = group;
    compositorRoutes_ = findRoutes(keymap_, group_);
    updateWorker();
}

const Routes& Client::activeRoutes() const {
    return compositorRoutes_.empty() ? fcitxRoutes_ : compositorRoutes_;
}

void Client::setFcitxRoutes(Routes routes) {
    fcitxRoutes_ = std::move(routes);
    updateWorker();
}

void Client::updateWorker() {
    if (activeRoutes().empty()) {
        stop();
        startAttempted_ = false;
    } else if (!startAttempted_) {
        start();
    }
}

void Client::start() {
    if (region_ || startAttempted_)
        return;
    startAttempted_ = true;
    const ipc::Fd device(open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW));
    const int openError = device.get() < 0 ? errno : 0;
    const bool useLauncher = (openError == EACCES || openError == EPERM) &&
        getxattr(TD_UINPUT_DAEMON_PATH, "security.capability", nullptr, 0) > 0;
    if (openError && !useLauncher) {
        TD_WARN("uinput: cannot open /dev/uinput (errno=" << openError << ")");
        return;
    }
    const ipc::Fd mem(ipc::createRegion(sizeof(Region)));
    if (mem.get() < 0)
        return;
    auto* writeable = mmap(nullptr, sizeof(Region), PROT_READ | PROT_WRITE,
                           MAP_SHARED, mem.get(), 0);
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
    // This is a one-off startup deadline, not a periodic task.
    const timespec setupBudget{0, 150000000};
    if (state(*region_) == State::Starting)
        wait(*region_, State::Starting, &setupBudget);
    if (state(*region_) != State::Idle) {
        TD_WARN("uinput: output worker could not initialize");
        stop();
    }
}

void Client::stop() {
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
            while (waitpid(child_, &status, 0) < 0 && errno == EINTR) {}
        }
        child_ = -1;
    }
}

bool Client::matchesPhysicalPress(char32_t cp, uint32_t xkbCode, bool shift) const {
    return td::uinput::matchesPhysicalPress(activeRoutes(), cp, xkbCode, shift);
}

bool Client::available() {
    if (activeRoutes().empty() || !region_ || child_ <= 0)
        return false;
    if (waitpid(child_, nullptr, WNOHANG) == child_) {
        child_ = -1;
        stop();
        return false;
    }
    return state(*region_) == State::Idle;
}

Result Client::submit(unsigned erase, std::u32string_view text, std::vector<uint16_t>& echo) {
    if (!available() || erase > maxErase || text.size() > maxKeys)
        return Result::Rejected;
    echo.assign(erase, KEY_BACKSPACE);
    const auto& routes = activeRoutes();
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
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + std::chrono::milliseconds(30);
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
        const auto remaining =
            std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - Clock::now()).count();
        if (remaining <= 0) {
            // Only an edit cancelled before the worker claims it can be replayed.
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
