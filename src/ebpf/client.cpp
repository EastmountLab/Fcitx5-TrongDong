/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* The client thread delivers asynchronous completions from a shared-memory
 * ring synchronized with process-shared futexes. */
#include "client.hpp"
#include "ipc-bootstrap.hpp"
#include "shm.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <climits>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <linux/futex.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef SYS_close_range
#define SYS_close_range 436
#endif

extern char** environ;

namespace td {
namespace {

uint64_t nowMs() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count());
}

uint64_t requestTimeoutMs() {
    const char* value = getenv("TRONGDONG_EBPF_REQUEST_TIMEOUT_MS");
    if (value != nullptr && value[0] != '\0') {
        const long parsed = strtol(value, nullptr, 10);
        if (parsed > 0 && parsed < 3600000)
            return static_cast<uint64_t>(parsed);
    }
    return 30000ULL;
}

int futexWait(uint32_t* word, uint32_t expected, int timeoutMs) {
    struct timespec timeout{.tv_sec = timeoutMs / 1000,
                            .tv_nsec = (static_cast<long>(timeoutMs) % 1000) * 1000000L};
    return static_cast<int>(syscall(SYS_futex, word, FUTEX_WAIT, expected,
                                    timeoutMs < 0 ? nullptr : &timeout, nullptr, 0));
}

int openPidfd(pid_t pid) {
#ifdef SYS_pidfd_open
    return static_cast<int>(syscall(SYS_pidfd_open, pid, 0));
#else
    (void)pid;
    return -1;
#endif
}

void drainEvent(int fd) {
    uint64_t signal = 0;
    while (read(fd, &signal, sizeof(signal)) < 0 && errno == EINTR) {
    }
}

void futexWake(uint32_t* word) {
    (void)syscall(SYS_futex, word, FUTEX_WAKE, INT_MAX, nullptr, nullptr, 0);
}

} // namespace

struct EbpfClientRegion {
    explicit EbpfClientRegion(pid_t child) : pidfd(openPidfd(child)) {}

    td_ebpf_shm_region* view = nullptr;
    int socket = -1;
    ipc::Fd pidfd;
    uint32_t generation = 0;

    ~EbpfClientRegion() {
        if (socket >= 0)
            close(socket);
        if (view != nullptr)
            munmap(view, sizeof(td_ebpf_shm_region));
    }
};

EbpfClient& EbpfClient::instance() {
    static EbpfClient* client = new EbpfClient();
    return *client;
}

EbpfClient::EbpfClient() = default;

EbpfClient::~EbpfClient() { shutdown(); }

void EbpfClient::startThreadsLocked() {
    if (started_)
        return;
    lifecycleWakeFd_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (lifecycleWakeFd_ < 0)
        return;
    stopping_ = false;
    started_ = true;
    lifecycleThread_ = std::thread(&EbpfClient::lifecycleLoop, this);
    completionThread_ = std::thread(&EbpfClient::completionLoop, this);
}

void EbpfClient::wakeLifecycleLocked() {
    if (lifecycleWakeFd_ < 0)
        return;
    const uint64_t signal = 1;
    while (write(lifecycleWakeFd_, &signal, sizeof(signal)) < 0 && errno == EINTR) {
    }
}

void EbpfClient::start() {
    std::scoped_lock lock(mutex_);
    startThreadsLocked();
    if (started_ && !desiredRunning_) {
        desiredRunning_ = true;
        wakeLifecycleLocked();
        cv_.notify_all();
    }
}

bool EbpfClient::attachLocked(int socket, int fd, pid_t child) {
    if (stopping_ || !desiredRunning_ || region_ || ipc::peerDisconnected(socket) ||
        !ipc::validRegion(fd, sizeof(td_ebpf_shm_region)))
        return false;
    auto region = std::make_shared<EbpfClientRegion>(child);
    auto* view = static_cast<td_ebpf_shm_region*>(
        mmap(nullptr, sizeof(td_ebpf_shm_region), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    if (view == MAP_FAILED)
        return false;
    region->view = view;
    if (__atomic_load_n(&view->control.ready, __ATOMIC_ACQUIRE) != 1U ||
        view->control.magic != TD_EBPF_SHM_MAGIC || view->control.version != TD_EBPF_SHM_VERSION ||
        view->control.size != sizeof(*view) || view->control.daemon_pid != child ||
        view->control.addon_pid != getpid() || view->control.generation == 0U)
        return false;
    region->socket = socket;
    region->generation = view->control.generation;
    region_ = std::move(region);
    publishPolicyLocked();
    publishActiveLocked();
    publishLogLevelLocked();
    cv_.notify_all();
    return true;
}

void EbpfClient::detachLocked() {
    if (region_ != nullptr) {
        auto* view = region_->view;
        __atomic_add_fetch(&view->control.wake, 1U, __ATOMIC_RELEASE);
        futexWake(&view->control.wake);
        (void)::shutdown(region_->socket, SHUT_RDWR);
        region_.reset();
    }
    cv_.notify_all();
}

bool EbpfClient::daemonAliveLocked() const {
    return region_ && __atomic_load_n(&region_->view->control.ready, __ATOMIC_ACQUIRE) == 1U &&
           !ipc::peerDisconnected(region_->socket);
}

void EbpfClient::setKeymapPolicy(uint32_t defaultMode, uint32_t defaultCodec,
                                 const std::vector<AppKeymapPolicy>& apps) {
    {
        std::scoped_lock lock(mutex_);
        keymapDefault_ = defaultMode;
        codecDefault_ = defaultCodec;
        appPolicies_ = apps;
        publishPolicyLocked();
    }
}

void EbpfClient::publishPolicyLocked() {
    if (region_ == nullptr || region_->view == nullptr)
        return;
    auto* view = region_->view;
    auto* ctl = &view->control;
    auto* pol = &view->policy;
    uint32_t seq = __atomic_load_n(&ctl->policy_seq, __ATOMIC_ACQUIRE);
    if ((seq & 1U) != 0U)
        ++seq;
    __atomic_store_n(&ctl->policy_seq, seq + 1U, __ATOMIC_RELEASE);
    pol->reserved_preset = 0;
    pol->reserved_key_count = 0;
    pol->keymap_default = keymapDefault_;
    pol->codec_default = codecDefault_;
    pol->reserved = 0;
    const uint32_t appCount =
        static_cast<uint32_t>(std::min<size_t>(appPolicies_.size(), TD_EBPF_SHM_KEYMAP_APPS_MAX));
    pol->keymap_app_count = appCount;
    std::memset(pol->keymap_apps, 0, sizeof(pol->keymap_apps));
    std::memset(pol->keymap_modes, 0, sizeof(pol->keymap_modes));
    std::memset(pol->codec_modes, 0, sizeof(pol->codec_modes));
    for (uint32_t i = 0; i < appCount; ++i) {
        const auto& policy = appPolicies_[i];
        const size_t n = std::min<size_t>(policy.app.size(), TD_EBPF_SHM_KEYMAP_APP_LEN - 1U);
        std::memcpy(pol->keymap_apps[i], policy.app.data(), n);
        pol->keymap_apps[i][n] = '\0';
        pol->keymap_modes[i] = policy.keymap;
        pol->codec_modes[i] = policy.codec;
    }
    __atomic_store_n(&ctl->policy_seq, seq + 2U, __ATOMIC_RELEASE);
    __atomic_add_fetch(&ctl->wake, 1U, __ATOMIC_RELEASE);
    futexWake(&ctl->wake);
}

void EbpfClient::publishActiveLocked() {
    if (region_ == nullptr || region_->view == nullptr)
        return;
    auto* view = region_->view;
    __atomic_store_n(&view->control.active, active_.load(std::memory_order_acquire) ? 1U : 0U,
                     __ATOMIC_RELEASE);
    __atomic_add_fetch(&view->control.wake, 1U, __ATOMIC_RELEASE);
    futexWake(&view->control.wake);
}

void EbpfClient::publishLogLevelLocked() {
    if (!region_)
        return;
    auto& ctl = region_->view->control;
    __atomic_store_n(&ctl.log_level, logLevel_, __ATOMIC_RELEASE);
    __atomic_add_fetch(&ctl.wake, 1U, __ATOMIC_RELEASE);
    futexWake(&ctl.wake);
}

void EbpfClient::setLogLevel(uint32_t level) {
    std::scoped_lock lock(mutex_);
    if (level > 5U || level + 1U == logLevel_)
        return;
    logLevel_ = level + 1U;
    publishLogLevelLocked();
}

std::string EbpfClient::focusedApp() {
    std::shared_ptr<EbpfClientRegion> region;
    {
        std::scoped_lock lock(mutex_);
        region = region_;
    }
    if (region == nullptr || region->view == nullptr)
        return {};
    const auto* ctl = &region->view->control;
    for (int attempt = 0; attempt < 3; ++attempt) {
        const uint32_t before = __atomic_load_n(&ctl->focused_app_seq, __ATOMIC_ACQUIRE);
        if ((before & 1U) != 0U)
            continue;
        char buffer[TD_EBPF_SHM_FOCUSED_APP_LEN];
        std::memcpy(buffer, ctl->focused_app, sizeof(buffer));
        const uint32_t after = __atomic_load_n(&ctl->focused_app_seq, __ATOMIC_ACQUIRE);
        if (before != after)
            continue;
        buffer[sizeof(buffer) - 1] = '\0';
        return std::string(buffer);
    }
    return {};
}

uint64_t EbpfClient::focusGeneration() {
    std::scoped_lock lock(mutex_);
    if (region_ == nullptr || region_->view == nullptr)
        return 0;
    return __atomic_load_n(&region_->view->control.focus_generation, __ATOMIC_ACQUIRE);
}

void EbpfClient::setActive(bool active) {
    active_.store(active, std::memory_order_release);
    (void)setenv("TRONGDONG_EBPF_ACTIVE", active ? "1" : "0", 1);
    std::scoped_lock lock(mutex_);
    if (!active && desiredRunning_) {
        desiredRunning_ = false;
        wakeLifecycleLocked();
    }
    publishActiveLocked();
    cv_.notify_all();
}

bool EbpfClient::available() {
    std::scoped_lock lock(mutex_);
    if (region_ != nullptr && daemonAliveLocked())
        return true;
    if (region_ != nullptr)
        detachLocked();
    if (desiredRunning_ || started_)
        cv_.notify_all();
    return false;
}

uint64_t EbpfClient::nextRequestId() { return nextId_.fetch_add(1, std::memory_order_relaxed); }

bool EbpfClient::emitAsync(uint64_t requestId, size_t count, std::u32string text, Completion done,
                           uint32_t keymapMode, std::optional<uint64_t> expectedFocus) {
    if (requestId == 0U || (count == 0U && text.empty()) || !done)
        return false;
    if (text.size() > TD_EBPF_SHM_TEXT_MAX || count > TD_EBPF_SHM_MAX_BACKSPACES)
        return false;
    std::scoped_lock lock(mutex_);
    if (stopping_ || !desiredRunning_ || !region_)
        return false;
    if (!daemonAliveLocked()) {
        detachLocked();
        cv_.notify_all();
        return false;
    }
    auto* view = region_->view;
    const uint64_t focus = __atomic_load_n(&view->control.focus_generation, __ATOMIC_ACQUIRE);
    if (expectedFocus && (*expectedFocus == 0U || *expectedFocus != focus))
        return false;
    td_ebpf_shm_request* slot = nullptr;
    uint32_t slotIndex = 0;
    for (uint32_t attempt = 0; attempt < TD_EBPF_SHM_SLOTS; ++attempt) {
        const uint32_t index = nextSlot_ % TD_EBPF_SHM_SLOTS;
        ++nextSlot_;
        auto& candidate = view->slots[index];
        uint32_t expected = TD_EBPF_SLOT_EMPTY;
        if (__atomic_compare_exchange_n(&candidate.state, &expected, TD_EBPF_SLOT_WRITING, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            slot = &candidate;
            slotIndex = index;
            break;
        }
    }
    if (slot == nullptr)
        return false;
    slot->id = requestId;
    slot->seq = nextSeq_++;
    slot->focus_generation = focus;
    slot->generation = region_->generation;
    slot->cancelled = 0U;
    slot->backspace_count = static_cast<uint32_t>(count);
    slot->text_len = static_cast<uint32_t>(text.size());
    slot->result = 0;
    slot->applied = 0U;
    std::memset(slot->reserved, 0, sizeof(slot->reserved));
    slot->reserved[0] = keymapMode;
    for (size_t i = 0; i < text.size(); ++i)
        slot->text[i] = static_cast<uint32_t>(text[i]);
    Outstanding record;
    record.region = region_;
    record.slot = slotIndex;
    record.id = requestId;
    record.seq = slot->seq;
    record.deadlineMs = nowMs() + requestTimeoutMs();
    record.done = std::move(done);
    outstanding_[requestId] = std::move(record);
    __atomic_store_n(&slot->state, TD_EBPF_SLOT_PENDING, __ATOMIC_RELEASE);
    __atomic_add_fetch(&view->control.wake, 1U, __ATOMIC_RELEASE);
    futexWake(&view->control.wake);
    cv_.notify_all();
    return true;
}

void EbpfClient::cancel(uint64_t requestId) {
    if (requestId == 0U)
        return;
    std::scoped_lock lock(mutex_);
    if (region_ == nullptr || region_->view == nullptr)
        return;
    auto* view = region_->view;
    const auto it = outstanding_.find(requestId);
    if (it != outstanding_.end()) {
        if (it->second.region.lock() != region_)
            return;
        auto& slot = view->slots[it->second.slot];
        if (slot.id == requestId && slot.seq == it->second.seq) {
            __atomic_store_n(&slot.cancelled, 1U, __ATOMIC_RELEASE);
            __atomic_add_fetch(&view->control.wake, 1U, __ATOMIC_RELEASE);
            futexWake(&view->control.wake);
        }
        return;
    }
    for (uint32_t i = 0; i < TD_EBPF_SHM_SLOTS; ++i) {
        auto& slot = view->slots[i];
        if (slot.id != requestId)
            continue;
        const uint32_t state = __atomic_load_n(&slot.state, __ATOMIC_ACQUIRE);
        if (state == TD_EBPF_SLOT_PENDING || state == TD_EBPF_SLOT_CLAIMED) {
            __atomic_store_n(&slot.cancelled, 1U, __ATOMIC_RELEASE);
            __atomic_add_fetch(&view->control.wake, 1U, __ATOMIC_RELEASE);
            futexWake(&view->control.wake);
        }
    }
}

void EbpfClient::invokeCallbacks(std::vector<std::pair<Completion, int>>& callbacks) {
    for (auto& [callback, result] : callbacks) {
        if (callback)
            callback(result);
    }
    callbacks.clear();
}

bool EbpfClient::spawnDaemon() {
    {
        std::scoped_lock lock(mutex_);
        if (stopping_ || !desiredRunning_)
            return false;
    }
    const char* daemonPath = getenv("TRONGDONG_EBPF_DAEMON_PATH");
    if (daemonPath == nullptr || daemonPath[0] == '\0')
        daemonPath = TD_EBPF_DAEMON_PATH;
    const std::string path(daemonPath);
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair) < 0)
        return false;
    ipc::Fd parent(pair[0]), childSocket(pair[1]);
    const int inherited = childSocket.get();
    const long limit = sysconf(_SC_OPEN_MAX);
    const pid_t pid = fork();
    if (pid < 0)
        return false;
    if (pid == 0) {
        close(pair[0]);
        if (inherited == ipc::childSocket) {
            if (fcntl(inherited, F_SETFD, 0) < 0)
                _exit(127);
        } else if (dup2(inherited, ipc::childSocket) < 0) {
            _exit(127);
        }
        if (inherited != ipc::childSocket)
            close(inherited);
        if (syscall(SYS_close_range, static_cast<unsigned>(ipc::childSocket + 1), ~0U, 0U) < 0) {
            if (limit <= 0)
                _exit(127);
            for (int fd = ipc::childSocket + 1; fd < limit; ++fd)
                close(fd);
        }
        char flag[] = "--ipc-fd=3";
        char* argv[] = {const_cast<char*>(path.c_str()), flag, nullptr};
        (void)syscall(SYS_execve, path.c_str(), argv, environ);
        _exit(127);
    }
    childSocket.reset();
    spawnedPid_.store(pid, std::memory_order_release);
    const uint64_t deadline = nowMs() + 5000ULL;
    for (;;) {
        {
            std::scoped_lock lock(mutex_);
            if (stopping_ || !desiredRunning_)
                break;
        }
        const uint64_t now = nowMs();
        if (now >= deadline)
            break;
        pollfd fds[] = {
            {.fd = parent.get(), .events = POLLIN, .revents = 0},
            {.fd = lifecycleWakeFd_, .events = POLLIN, .revents = 0},
        };
        const int ready = poll(fds, 2, static_cast<int>(deadline - now));
        if (ready < 0 && errno == EINTR)
            continue;
        if (ready <= 0)
            break;
        if (fds[1].revents != 0) {
            drainEvent(lifecycleWakeFd_);
            // Recheck desiredRunning_ before handling the socket.
            continue;
        }
        if (!(fds[0].revents & POLLIN))
            break;
        ipc::Fd fd(ipc::receiveRegion(parent.get()));
        std::scoped_lock lock(mutex_);
        if (fd.get() >= 0 && attachLocked(parent.get(), fd.get(), pid)) {
            (void)parent.release();
            return true;
        }
        break;
    }
    parent.reset();
    (void)retireChild();
    return false;
}

bool EbpfClient::retireChild() {
    // Only the lifecycle thread owns child reaping until shutdown joins it.
    const pid_t pid = spawnedPid_.load(std::memory_order_acquire);
    if (pid <= 0)
        return true;

    const ipc::Fd pidfd(openPidfd(pid));
    auto reapWithin = [pid, &pidfd](uint64_t milliseconds) {
        const auto deadline = nowMs() + milliseconds;
        for (;;) {
            int status = 0;
            const pid_t result = waitpid(pid, &status, WNOHANG);
            if (result == pid || (result < 0 && errno == ECHILD))
                return true;
            const uint64_t now = nowMs();
            if (now >= deadline || (result < 0 && errno != EINTR))
                return false;
            if (pidfd.get() >= 0) {
                pollfd fd{.fd = pidfd.get(), .events = POLLIN, .revents = 0};
                if (poll(&fd, 1, static_cast<int>(deadline - now)) < 0 && errno != EINTR)
                    return false;
            } else {
                // Older kernels: use a bounded wait only during teardown.
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }
    };
    if (!reapWithin(200)) {
        (void)kill(pid, SIGTERM);
        if (!reapWithin(200)) {
            (void)kill(pid, SIGKILL);
            if (!reapWithin(200))
                return false; // Keep ownership; never overlap two sessions.
        }
    }
    spawnedPid_.store(0, std::memory_order_release);
    return true;
}

void EbpfClient::lifecycleLoop() {
    while (true) {
        std::shared_ptr<EbpfClientRegion> region;
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [&] { return stopping_ || desiredRunning_ || region_; });
            if (stopping_)
                return;
            region = region_;
        }
        if (region) {
            // The bootstrap socket has no post-handshake messages: any
            // readability, half-close or HUP means this session must retire.
            pollfd fds[] = {
                {.fd = region->socket, .events = POLLIN | POLLRDHUP, .revents = 0},
                {.fd = lifecycleWakeFd_, .events = POLLIN, .revents = 0},
                {.fd = region->pidfd.get(), .events = POLLIN, .revents = 0},
            };
            int ready;
            do {
                ready = poll(fds, 3, -1);
            } while (ready < 0 && errno == EINTR);
            if (fds[1].revents != 0)
                drainEvent(lifecycleWakeFd_);
            if (ready < 0 || fds[0].revents != 0 || fds[2].revents != 0) {
                {
                    std::scoped_lock lock(mutex_);
                    if (region_ == region)
                        detachLocked();
                }
                // Reap children that disconnect while the addon is inactive too.
                (void)retireChild();
            }
            continue;
        }
        if (!retireChild() || !spawnDaemon()) {
            std::unique_lock lock(mutex_);
            // An actual launch failure still gets a bounded restart backoff.
            cv_.wait_for(lock, std::chrono::milliseconds(250),
                         [&] { return stopping_ || !desiredRunning_; });
        }
    }
}

void EbpfClient::completionLoop() {
    while (true) {
        std::vector<std::pair<Completion, int>> callbacks;
        bool waitOnFutex = false;
        uint64_t waitDeadline = UINT64_MAX;
        uint32_t expectedWake = 0;
        std::shared_ptr<EbpfClientRegion> region;
        {
            std::unique_lock lock(mutex_);
            if (stopping_)
                break;
            if (region_ == nullptr) {
                if (!outstanding_.empty()) {
                    for (auto& [id, record] : outstanding_) {
                        if (!record.completed) {
                            record.completed = true;
                            callbacks.emplace_back(std::move(record.done), -ECONNRESET);
                        }
                    }
                    outstanding_.clear();
                }
                lock.unlock();
                invokeCallbacks(callbacks);
                lock.lock();
                cv_.wait(lock,
                         [&] { return stopping_ || region_ != nullptr || !outstanding_.empty(); });
                continue;
            }
            region = region_;
            // Read the sequence before testing readiness or inspecting slots.
            // A daemon shutdown racing those checks then invalidates the wait.
            expectedWake = __atomic_load_n(&region->view->control.wake, __ATOMIC_ACQUIRE);
            if (!daemonAliveLocked()) {
                detachLocked();
                for (auto& [id, record] : outstanding_) {
                    if (!record.completed) {
                        record.completed = true;
                        callbacks.emplace_back(std::move(record.done), -ECONNRESET);
                    }
                }
                outstanding_.clear();
                lock.unlock();
                invokeCallbacks(callbacks);
                continue;
            }
            const uint64_t now = nowMs();
            for (auto it = outstanding_.begin(); it != outstanding_.end();) {
                auto& record = it->second;
                if (record.region.lock() != region) {
                    if (!record.completed)
                        callbacks.emplace_back(std::move(record.done), -ECONNRESET);
                    it = outstanding_.erase(it);
                    continue;
                }
                auto& slot = region->view->slots[record.slot];
                const uint32_t state = __atomic_load_n(&slot.state, __ATOMIC_ACQUIRE);
                if (state == TD_EBPF_SLOT_DONE || state == TD_EBPF_SLOT_CANCELLED ||
                    state == TD_EBPF_SLOT_FAILED) {
                    if (slot.id == record.id && slot.seq == record.seq &&
                        slot.generation == region->generation) {
                        const int result = slot.result;
                        __atomic_store_n(&slot.state, TD_EBPF_SLOT_EMPTY, __ATOMIC_RELEASE);
                        if (!record.completed) {
                            record.completed = true;
                            callbacks.emplace_back(std::move(record.done), result);
                        }
                        it = outstanding_.erase(it);
                        continue;
                    }
                    if (!record.completed) {
                        record.completed = true;
                        callbacks.emplace_back(std::move(record.done), -ESTALE);
                    }
                    it = outstanding_.erase(it);
                    continue;
                }
                if (!record.completed && now >= record.deadlineMs) {
                    __atomic_store_n(&slot.cancelled, 1U, __ATOMIC_RELEASE);
                    __atomic_store_n(&region->view->control.shutdown_requested, 1U,
                                     __ATOMIC_RELEASE);
                    callbacks.emplace_back(std::move(record.done), -ETIMEDOUT);
                    outstanding_.erase(it);
                    // Don't recycle slots while the old child could still own them.
                    detachLocked();
                    break;
                }
                waitDeadline = std::min(waitDeadline, record.deadlineMs);
                ++it;
            }
            waitOnFutex = callbacks.empty();
        }
        invokeCallbacks(callbacks);
        if (waitOnFutex && region != nullptr) {
            // SHM readiness changes use the same wake word as completions.
            // Without outstanding work, sleep indefinitely on that word.
            if (waitDeadline == UINT64_MAX) {
                futexWait(&region->view->control.wake, expectedWake, -1);
            } else {
                const uint64_t now = nowMs();
                if (now < waitDeadline)
                    futexWait(&region->view->control.wake, expectedWake,
                              static_cast<int>(std::min<uint64_t>(waitDeadline - now, INT_MAX)));
            }
        }
    }
}

void EbpfClient::shutdown() {
    std::vector<std::pair<Completion, int>> callbacks;
    {
        std::scoped_lock lock(mutex_);
        if (!started_ && region_ == nullptr)
            return;
        stopping_ = true;
        desiredRunning_ = false;
        wakeLifecycleLocked();
        if (region_ != nullptr && region_->view != nullptr) {
            __atomic_store_n(&region_->view->control.shutdown_requested, 1U, __ATOMIC_RELEASE);
            __atomic_add_fetch(&region_->view->control.wake, 1U, __ATOMIC_RELEASE);
            futexWake(&region_->view->control.wake);
        }
        for (auto& [id, record] : outstanding_) {
            if (!record.completed) {
                record.completed = true;
                callbacks.emplace_back(std::move(record.done), -ESHUTDOWN);
            }
        }
        outstanding_.clear();
        cv_.notify_all();
    }
    invokeCallbacks(callbacks);
    if (lifecycleThread_.joinable() && lifecycleThread_.get_id() != std::this_thread::get_id())
        lifecycleThread_.join();
    if (completionThread_.joinable() && completionThread_.get_id() != std::this_thread::get_id())
        completionThread_.join();
    {
        std::scoped_lock lock(mutex_);
        detachLocked();
    }
    (void)retireChild();
    {
        std::scoped_lock lock(mutex_);
        if (lifecycleWakeFd_ >= 0) {
            close(lifecycleWakeFd_);
            lifecycleWakeFd_ = -1;
        }
        started_ = false;
        stopping_ = false;
    }
}
} // namespace td
