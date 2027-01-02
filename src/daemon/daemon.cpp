/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* The eBPF keyboard daemon: the only process that needs CAP_BPF,
 * CAP_PERFMON and CAP_NET_ADMIN.  It exclusively owns the SOCKMAP transport,
 * the wire observer, the fd source, the keymap builder and the keyboard
 * injection worker.  The fcitx5 addon talks to it over the shared-memory ring
 * in ebpf/shm.h and holds no capability.
 *
 * Lifecycle: the addon spawns this daemon with one end of a private socket.
 * This process publishes a fresh ring on that socket after initialization.
 * A disconnect ends the session and retires its ring.
 */
#include "fcitx/log.hpp"
#include "ipc-bootstrap.hpp"
#include "keyboard.hpp"
#include "launcher-auth.hpp"
#include "shm.h"
#include "wayland-observer.hpp"

#include <algorithm>
#include <atomic>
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
#include <string>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace td {
namespace {

std::atomic<bool> g_stopRequested{false};

static_assert(std::atomic<uint32_t*>::is_always_lock_free);
std::atomic<uint32_t*> g_signalWake{nullptr};

void futexWake(uint32_t* word) {
    (void)syscall(SYS_futex, word, FUTEX_WAKE, INT_MAX, nullptr, nullptr, 0);
}

void handleSignal(int) {
    const int savedErrno = errno;
    g_stopRequested.store(true, std::memory_order_release);
    if (auto* wake = g_signalWake.load(std::memory_order_acquire)) {
        __atomic_add_fetch(wake, 1U, __ATOMIC_RELEASE);
        futexWake(wake);
    }
    errno = savedErrno;
}

int futexWait(uint32_t* word, uint32_t expected) {
    return static_cast<int>(syscall(SYS_futex, word, FUTEX_WAIT, expected, nullptr, nullptr, 0));
}

void publishCompletion(td_ebpf_shm_region* region, uint32_t slotIndex, uint64_t id, uint64_t seq,
                       uint32_t generation, int result, size_t applied) {
    auto& slot = region->slots[slotIndex];
    if (__atomic_load_n(&slot.id, __ATOMIC_ACQUIRE) != id ||
        __atomic_load_n(&slot.seq, __ATOMIC_ACQUIRE) != seq ||
        __atomic_load_n(&slot.generation, __ATOMIC_ACQUIRE) != generation)
        return;
    uint32_t expected = TD_EBPF_SLOT_CLAIMED;
    if (!__atomic_compare_exchange_n(&slot.state, &expected, TD_EBPF_SLOT_CLAIMED, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return;
    slot.result = result;
    slot.applied = static_cast<uint32_t>(std::min<size_t>(applied, UINT32_MAX));
    const uint32_t terminal =
        result == 0 ? TD_EBPF_SLOT_DONE
                    : (result == -ECANCELED ? TD_EBPF_SLOT_CANCELLED : TD_EBPF_SLOT_FAILED);
    __atomic_store_n(&slot.state, terminal, __ATOMIC_RELEASE);
    futexWake(&slot.state);
    __atomic_add_fetch(&region->control.wake, 1U, __ATOMIC_RELEASE);
    futexWake(&region->control.wake);
}

} // namespace
} // namespace td

int main(int argc, char** argv) {
    using namespace td;
    signal(SIGPIPE, SIG_IGN);
    struct sigaction action{};
    action.sa_handler = handleSignal;
    sigemptyset(&action.sa_mask);
    sigaction(SIGTERM, &action, nullptr);
    sigaction(SIGINT, &action, nullptr);

    if (argc != 2 || std::strcmp(argv[1], "--ipc-fd=3") != 0)
        return 1;
    ipc::Fd socket(ipc::childSocket);
    const pid_t initialParent = getppid();
    struct ucred peer{};
    socklen_t peerSize = sizeof(peer);
    int type = 0;
    socklen_t typeSize = sizeof(type);
    if (initialParent <= 1 || getsockopt(socket.get(), SOL_SOCKET, SO_TYPE, &type, &typeSize) < 0 ||
        type != SOCK_SEQPACKET ||
        getsockopt(socket.get(), SOL_SOCKET, SO_PEERCRED, &peer, &peerSize) < 0 ||
        peerSize != sizeof(peer) || peer.pid != initialParent || peer.uid != getuid() ||
        fcntl(socket.get(), F_SETFD, FD_CLOEXEC) < 0 || ipc::peerDisconnected(socket.get()))
        return 1;

    if (!ipc::trustedFcitxLauncher(initialParent, TD_FCITX5_EXECUTABLE) ||
        getppid() != initialParent) {
        TD_WARN("daemon bootstrap: untrusted Fcitx5 launcher");
        return 1;
    }

    ipc::Fd fd(ipc::createRegion(sizeof(td_ebpf_shm_region)));
    if (fd.get() < 0) {
        TD_WARN("ebpf-daemon: cannot create private IPC region");
        return 1;
    }
    auto* region = static_cast<td_ebpf_shm_region*>(
        mmap(nullptr, sizeof(td_ebpf_shm_region), PROT_READ | PROT_WRITE, MAP_SHARED, fd.get(), 0));
    if (region == MAP_FAILED) {
        TD_WARN("ebpf-daemon: mmap failed");
        return 1;
    }
    region->control.magic = TD_EBPF_SHM_MAGIC;
    region->control.version = TD_EBPF_SHM_VERSION;
    region->control.size = sizeof(*region);
    region->control.daemon_pid = getpid();
    region->control.addon_pid = initialParent;
    // This value is local to a single, never-reused mapping.
    region->control.generation = 1U;

    auto& observer = EbpfWaylandObserver::instance();
    observer.setExcludedPid(initialParent);
    observer.bindSessionWake(socket.get(), &region->control.wake);

    const char* activeEnv = getenv("TRONGDONG_EBPF_ACTIVE");
    const bool initialActive = activeEnv != nullptr && activeEnv[0] == '1';
    auto& keyboard = EbpfKeyboard::instance();
    keyboard.setActive(initialActive);
    if (!keyboard.start()) {
        TD_WARN("ebpf-daemon: kernel backend unavailable; exiting");
        munmap(region, sizeof(td_ebpf_shm_region));
        return 1;
    }
    region->control.active = initialActive ? 1U : 0U;

    /* READY follows BPF setup, verified capability drop and runtime seccomp.
     * It does not mean a focused client is ready. */
    __atomic_store_n(&region->control.ready, 1U, __ATOMIC_RELEASE);
    if (!ipc::sendRegion(socket.get(), fd.get())) {
        keyboard.shutdown();
        munmap(region, sizeof(*region));
        return 1;
    }
    fd.reset();
    // This mapping remains valid through process exit, including signal
    // delivery on any runtime thread.
    g_signalWake.store(&region->control.wake, std::memory_order_release);

    uint32_t lastPolicySeq = 0;
    uint32_t lastLogLevel = 0;
    uint64_t lastFocusGen = 0;
    uint32_t lastScannedWake = UINT32_MAX;
    bool lastActive = false;
    std::string lastFocusedApp;

    while (!g_stopRequested.load(std::memory_order_acquire)) {
        // Snapshot before reading control fields so an update racing with this
        // pass makes the subsequent futex wait return immediately.
        const uint32_t wakeBefore = __atomic_load_n(&region->control.wake, __ATOMIC_ACQUIRE);
        if (__atomic_load_n(&region->control.shutdown_requested, __ATOMIC_ACQUIRE) != 0U ||
            observer.sessionDisconnected() || g_stopRequested.load(std::memory_order_acquire))
            break;

        const uint32_t logLevel = __atomic_load_n(&region->control.log_level, __ATOMIC_ACQUIRE);
        if (logLevel != lastLogLevel && logLevel >= 1U && logLevel <= 6U) {
            td::setDaemonLogLevel(logLevel - 1U);
            lastLogLevel = logLevel;
        }

        /* Publish the observer focus epoch before serving requests. */
        const uint64_t focusGen = EbpfWaylandObserver::instance().focusGeneration();
        if (focusGen != lastFocusGen) {
            lastFocusGen = focusGen;
            __atomic_store_n(&region->control.focus_generation, focusGen, __ATOMIC_RELEASE);
        }
        const std::string focusedApp = EbpfWaylandObserver::instance().focusedAppId();
        if (focusedApp != lastFocusedApp) {
            lastFocusedApp = focusedApp;
            auto& ctl = region->control;
            uint32_t seq = __atomic_load_n(&ctl.focused_app_seq, __ATOMIC_ACQUIRE);
            if ((seq & 1U) != 0U)
                ++seq;
            __atomic_store_n(&ctl.focused_app_seq, seq + 1U, __ATOMIC_RELEASE);
            std::memset(ctl.focused_app, 0, sizeof(ctl.focused_app));
            const size_t len = std::min(focusedApp.size(), sizeof(ctl.focused_app) - 1);
            std::memcpy(ctl.focused_app, focusedApp.data(), len);
            __atomic_store_n(&ctl.focused_app_seq, seq + 2U, __ATOMIC_RELEASE);
        }

        /* Apply a policy update only when the seqlock is stable. */
        const uint32_t policySeq = __atomic_load_n(&region->control.policy_seq, __ATOMIC_ACQUIRE);
        if (policySeq != lastPolicySeq && (policySeq & 1U) == 0U) {
            td_ebpf_shm_policy snapshot{};
            std::memcpy(&snapshot, &region->policy, sizeof(snapshot));
            const uint32_t verify = __atomic_load_n(&region->control.policy_seq, __ATOMIC_ACQUIRE);
            if (verify == policySeq) {
                const uint32_t appCount =
                    std::min<uint32_t>(snapshot.keymap_app_count, TD_EBPF_SHM_KEYMAP_APPS_MAX);
                std::vector<AppKeymapPolicy> appPolicies;
                appPolicies.reserve(appCount);
                for (uint32_t i = 0; i < appCount; ++i) {
                    char app[TD_EBPF_SHM_KEYMAP_APP_LEN];
                    std::memcpy(app, snapshot.keymap_apps[i], sizeof(app));
                    app[sizeof(app) - 1] = '\0';
                    if (app[0] != '\0')
                        appPolicies.push_back(AppKeymapPolicy{app, snapshot.keymap_modes[i],
                                                              snapshot.codec_modes[i]});
                }
                const uint32_t defaultCodec = snapshot.codec_default < TD_CODEC_COUNT
                                                  ? snapshot.codec_default
                                                  : TD_CODEC_UNICODE;
                keyboard.setKeymapPolicy(snapshot.keymap_default, defaultCodec, appPolicies);
                lastPolicySeq = policySeq;
            }
        }
        const bool active = __atomic_load_n(&region->control.active, __ATOMIC_ACQUIRE) != 0U;
        if (active != lastActive) {
            lastActive = active;
            keyboard.setActive(active);
        }

        // The observer wakes this futex for observer state changes and
        // socket hangup; the addon wakes it for control changes and edits.
        if (wakeBefore == lastScannedWake) {
            (void)futexWait(&region->control.wake, wakeBefore);
            continue;
        }
        lastScannedWake = wakeBefore;
        bool served = false;

        /* Propagate cancellation to requests already claimed by the worker. */
        for (uint32_t i = 0; i < TD_EBPF_SHM_SLOTS; ++i) {
            auto& slot = region->slots[i];
            if (__atomic_load_n(&slot.state, __ATOMIC_ACQUIRE) == TD_EBPF_SLOT_CLAIMED &&
                __atomic_load_n(&slot.cancelled, __ATOMIC_ACQUIRE) != 0U)
                keyboard.cancel(__atomic_load_n(&slot.id, __ATOMIC_ACQUIRE));
        }

        /* Claim pending requests in producer sequence order (FIFO). */
        for (uint32_t round = 0; round < TD_EBPF_SHM_SLOTS; ++round) {
            uint32_t bestIndex = UINT32_MAX;
            uint64_t bestSeq = UINT64_MAX;
            for (uint32_t i = 0; i < TD_EBPF_SHM_SLOTS; ++i) {
                auto& slot = region->slots[i];
                if (__atomic_load_n(&slot.state, __ATOMIC_ACQUIRE) != TD_EBPF_SLOT_PENDING)
                    continue;
                const uint64_t seq = __atomic_load_n(&slot.seq, __ATOMIC_ACQUIRE);
                if (seq < bestSeq) {
                    bestSeq = seq;
                    bestIndex = i;
                }
            }
            if (bestIndex == UINT32_MAX)
                break;
            auto& slot = region->slots[bestIndex];
            uint32_t expected = TD_EBPF_SLOT_PENDING;
            if (!__atomic_compare_exchange_n(&slot.state, &expected, TD_EBPF_SLOT_CLAIMED, false,
                                             __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
                continue;
            served = true;
            const uint64_t id = __atomic_load_n(&slot.id, __ATOMIC_ACQUIRE);
            const uint64_t seq = __atomic_load_n(&slot.seq, __ATOMIC_ACQUIRE);
            const uint32_t generation = __atomic_load_n(&slot.generation, __ATOMIC_ACQUIRE);
            const uint32_t count = __atomic_load_n(&slot.backspace_count, __ATOMIC_ACQUIRE);
            const uint32_t textLen = __atomic_load_n(&slot.text_len, __ATOMIC_ACQUIRE);
            const uint64_t requestFocus = __atomic_load_n(&slot.focus_generation, __ATOMIC_ACQUIRE);
            const uint32_t cancelled = __atomic_load_n(&slot.cancelled, __ATOMIC_ACQUIRE);
            if (id == 0U || seq == 0U || generation != region->control.generation ||
                textLen > TD_EBPF_SHM_TEXT_MAX || count > TD_EBPF_SHM_MAX_BACKSPACES) {
                publishCompletion(region, bestIndex, id, seq, generation, -EINVAL, 0);
                continue;
            }
            // Rejection before enqueue: no event could have been emitted.
            if (cancelled != 0U) {
                TD_WARN("ebpf: edit rejected before enqueue (id=" << id << ", reason=cancelled)");
                publishCompletion(region, bestIndex, id, seq, generation, -EAGAIN, 0);
                continue;
            }
            FocusGenerationCounts focusCounts;
            const uint64_t currentFocus =
                EbpfWaylandObserver::instance().focusGeneration(&focusCounts);
            if (requestFocus == 0U || requestFocus != currentFocus) {
                TD_WARN("ebpf: edit rejected before send: focus generation mismatch (id="
                        << id << ", request=" << requestFocus << ", current=" << currentFocus
                        << ") focus totals:"
                        << " wl_enter=" << focusCounts.waylandEnter << " wl_leave="
                        << focusCounts.waylandLeave << " x11_in=" << focusCounts.x11FocusIn
                        << " x11_out=" << focusCounts.x11FocusOut
                        << " x11_key_target=" << focusCounts.x11KeyTarget
                        << " connection_lost=" << focusCounts.connectionLost
                        << " refresh_error=" << focusCounts.refreshError
                        << " keyboard_poll_error=" << focusCounts.keyboardPollError
                        << " wire_poll_error=" << focusCounts.wirePollError);
                publishCompletion(region, bestIndex, id, seq, generation, -EAGAIN, 0);
                continue;
            }
            std::u32string text;
            if (textLen > 0U) {
                text.resize(textLen);
                for (uint32_t i = 0; i < textLen; ++i)
                    text[i] =
                        static_cast<char32_t>(__atomic_load_n(&slot.text[i], __ATOMIC_ACQUIRE));
            }
            const char* rejection = keyboard.emitAsync(
                id, count, std::move(text),
                [region, bestIndex, id, seq, generation](int result, size_t applied) {
                    publishCompletion(region, bestIndex, id, seq, generation, result, applied);
                },
                requestFocus);
            if (rejection) {
                TD_WARN("ebpf: edit rejected before enqueue (id=" << id << ", reason=" << rejection
                                                                  << ")");
                // Distinguish transient focus-target failures from a stale
                // slot so the addon retries eBPF after a short pause instead
                // of forcing its fallback lane for the whole focus epoch.
                const bool transient =
                    std::strcmp(rejection, "wayland-target-unverified") == 0 ||
                    std::strcmp(rejection, "x11-target-unverified") == 0 ||
                    std::strcmp(rejection, "x11-focus-unavailable") == 0 ||
                    std::strcmp(rejection, "x11-connection-unavailable") == 0 ||
                    std::strcmp(rejection, "focus-generation-changed-during-capture") == 0;
                publishCompletion(region, bestIndex, id, seq, generation,
                                  transient ? -ENOTCONN : -EAGAIN, 0);
            }
        }

        if (!served) {
            (void)futexWait(&region->control.wake, wakeBefore);
        }
    }

    __atomic_store_n(&region->control.ready, 0U, __ATOMIC_RELEASE);
    __atomic_add_fetch(&region->control.wake, 1U, __ATOMIC_RELEASE);
    futexWake(&region->control.wake);
    keyboard.shutdown();
    return 0;
}
