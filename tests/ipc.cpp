/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "ebpf/client.hpp"
#include "ebpf/ipc-bootstrap.hpp"
#include "ebpf/shm.h"
#include "linux-preflight.hpp"

#include <cassert>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <limits>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <thread>

using namespace std::chrono_literals;

static volatile std::sig_atomic_t disconnectIdle = 0;

static int mockDaemon() {
    constexpr int socket = td::ipc::childSocket;
    const char* mode = std::getenv("TD_IPC_TEST_MODE");
    assert(mode);
    const char* marker = std::getenv("TD_IPC_TEST_MARKER");
    assert(marker);
    td::ipc::Fd firstFile(open(marker, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600));
    const bool first = firstFile.get() >= 0;
    assert(first || errno == EEXIST);
    const bool idle = std::strcmp(mode, "idle-disconnect") == 0;
    if (first && idle)
        assert(std::signal(SIGUSR1, [](int) { disconnectIdle = 1; }) != SIG_ERR);
    if (!first && idle) {
        std::ofstream restartFile(std::string(marker) + ".restarted");
        assert(restartFile.good());
    }
    if (first) {
        std::ofstream pidFile(std::string(marker) + ".pid");
        pidFile << getpid();
        assert(pidFile.good());
        // The recovery path must not rely on a cooperative SIGTERM handler.
        assert(std::signal(SIGTERM, SIG_IGN) != SIG_ERR);
    }
    td::ipc::Fd fd(td::ipc::createRegion(sizeof(td_ebpf_shm_region)));
    assert(fd.get() >= 0);
    auto* region = static_cast<td_ebpf_shm_region*>(
        mmap(nullptr, sizeof(td_ebpf_shm_region), PROT_READ | PROT_WRITE, MAP_SHARED, fd.get(), 0));
    assert(region != MAP_FAILED);
    region->control.magic = TD_EBPF_SHM_MAGIC;
    region->control.version = TD_EBPF_SHM_VERSION;
    region->control.size = sizeof(*region);
    region->control.daemon_pid = getpid();
    region->control.addon_pid = getppid();
    region->control.generation = 1;
    __atomic_store_n(&region->control.ready, 1U, __ATOMIC_RELEASE);
    assert(td::ipc::sendRegion(socket, fd.get()));
    fd.reset();

    bool wrotePolicy = false;
    while (!td::ipc::peerDisconnected(socket) &&
           !__atomic_load_n(&region->control.shutdown_requested, __ATOMIC_ACQUIRE)) {
        if (first && idle && disconnectIdle != 0) {
            // Leave the process alive and READY set: socket half-close alone
            // must wake the addon running without any outstanding edits.
            assert(shutdown(socket, SHUT_WR) == 0);
            std::this_thread::sleep_for(12s);
            return 1;
        }
        if (std::strcmp(mode, "policy") == 0) {
            const uint32_t seq = __atomic_load_n(&region->control.policy_seq, __ATOMIC_ACQUIRE);
            if (!wrotePolicy && seq != 0U && (seq & 1U) == 0U) {
                td_ebpf_shm_policy snapshot{};
                std::memcpy(&snapshot, &region->policy, sizeof(snapshot));
                const uint32_t verify =
                    __atomic_load_n(&region->control.policy_seq, __ATOMIC_ACQUIRE);
                if (verify == seq && snapshot.keymap_app_count > 0U) {
                    std::ofstream out(std::string(marker) + ".policy");
                    out << snapshot.codec_default << ' ' << snapshot.keymap_default << ' '
                        << snapshot.keymap_app_count << '\n';
                    for (uint32_t i = 0;
                         i < snapshot.keymap_app_count && i < TD_EBPF_SHM_KEYMAP_APPS_MAX; ++i) {
                        char app[TD_EBPF_SHM_KEYMAP_APP_LEN];
                        std::memcpy(app, snapshot.keymap_apps[i], sizeof(app));
                        app[sizeof(app) - 1] = '\0';
                        out << app << ' ' << static_cast<unsigned>(snapshot.keymap_modes[i]) << ' '
                            << static_cast<unsigned>(snapshot.codec_modes[i]) << '\n';
                    }
                    wrotePolicy = true;
                }
            }
            std::this_thread::sleep_for(1ms);
            continue;
        }
        for (auto& slot : region->slots) {
            if (__atomic_load_n(&slot.state, __ATOMIC_ACQUIRE) != TD_EBPF_SLOT_PENDING)
                continue;
            if (first) {
                assert(slot.id == 1U);
                if (std::strcmp(mode, "exit") == 0)
                    return 0;
                if (std::strcmp(mode, "stuck-exit") == 0) {
                    __atomic_store_n(&region->control.ready, 0U, __ATOMIC_RELEASE);
                    __atomic_add_fetch(&region->control.wake, 1U, __ATOMIC_RELEASE);
                    (void)syscall(SYS_futex, &region->control.wake, FUTEX_WAKE,
                                  std::numeric_limits<int>::max(), nullptr, nullptr, 0);
                }
                // Simulate a stalled request or a stalled shutdown.
                std::this_thread::sleep_for(12s);
                return 1;
            }
            // An old request must not reappear on the new region.
            assert(slot.id >= 2U && slot.id <= 4U);
            slot.result = 42 + static_cast<int>(
                                   __atomic_load_n(&region->control.log_level, __ATOMIC_ACQUIRE));
            __atomic_store_n(&slot.state, TD_EBPF_SLOT_DONE, __ATOMIC_RELEASE);
            __atomic_add_fetch(&region->control.wake, 1U, __ATOMIC_RELEASE);
            (void)syscall(SYS_futex, &region->control.wake, FUTEX_WAKE,
                          std::numeric_limits<int>::max(), nullptr, nullptr, 0);
        }
        std::this_thread::sleep_for(1ms);
    }
    return 0;
}

static void testBootstrap() {
    int pair[2];
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair) == 0);
    td::ipc::Fd sender(pair[0]), receiver(pair[1]);
    td::ipc::Fd original(td::ipc::createRegion(4096));
    assert(original.get() >= 0);
    assert(ftruncate(original.get(), 8192) == -1 && errno == EPERM);
    assert(ftruncate(original.get(), 2048) == -1 && errno == EPERM);
    assert(td::ipc::sendRegion(sender.get(), original.get()));
    td::ipc::Fd received(td::ipc::receiveRegion(receiver.get()));
    assert(td::ipc::validRegion(received.get(), 4096));
    assert(!td::ipc::validRegion(received.get(), 2048));
    assert(fcntl(received.get(), F_GETFD) & FD_CLOEXEC);
    assert(!td::ipc::peerDisconnected(receiver.get()));
    assert(send(sender.get(), "R", 1, 0) == 1);
    assert(td::ipc::receiveRegion(receiver.get()) == -1);
    sender.reset();
    assert(td::ipc::peerDisconnected(receiver.get()));
}

static void waitForDaemon(td::EbpfClient& client) {
    const auto deadline = std::chrono::steady_clock::now() + 8s;
    while (!client.available() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(5ms);
    assert(client.available());
}

static void testIdleDisconnect(td::EbpfClient& client, const std::filesystem::path& marker) {
    const auto idleMarker = marker.string() + ".idle";
    assert(setenv("TD_IPC_TEST_MODE", "idle-disconnect", 1) == 0);
    assert(setenv("TD_IPC_TEST_MARKER", idleMarker.c_str(), 1) == 0);
    client.start();
    waitForDaemon(client);
    pid_t oldPid = 0;
    assert(std::ifstream(idleMarker + ".pid") >> oldPid);
    assert(oldPid > 0);
    assert(kill(oldPid, SIGUSR1) == 0);

    const auto deadline = std::chrono::steady_clock::now() + 8s;
    while (!std::filesystem::exists(idleMarker + ".restarted") &&
           std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(5ms);
    assert(std::filesystem::exists(idleMarker + ".restarted"));
    siginfo_t info{};
    assert(waitid(P_PID, static_cast<id_t>(oldPid), &info, WEXITED | WNOHANG | WNOWAIT) == -1 &&
           errno == ECHILD);
    waitForDaemon(client);
    client.shutdown();
}

static int testPolicy() {
    char directory[] = "/tmp/td-ipc-policy.XXXXXX";
    assert(mkdtemp(directory));
    const auto marker = std::filesystem::path(directory) / "policy-session";
    assert(setenv("TD_IPC_TEST_MODE", "policy", 1) == 0);
    assert(setenv("TD_IPC_TEST_MARKER", marker.c_str(), 1) == 0);
    assert(setenv("TRONGDONG_EBPF_DAEMON_PATH", "/proc/self/exe", 1) == 0);
    auto& client = td::EbpfClient::instance();
    client.start();
    waitForDaemon(client);
    const std::vector<td::AppKeymapPolicy> apps{
        {"appA", TD_EBPF_KEYMAP_AUTO, TD_CODEC_TCVN3},
        {"appB", TD_EBPF_KEYMAP_EXTENDED, TD_CODEC_VNI_WINDOWS},
    };
    client.setKeymapPolicy(TD_EBPF_KEYMAP_EXTENDED, TD_CODEC_VNI_WINDOWS, apps);
    const auto policyFile = std::string(marker) + ".policy";
    const auto deadline = std::chrono::steady_clock::now() + 8s;
    while (!std::filesystem::exists(policyFile) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(5ms);
    assert(std::filesystem::exists(policyFile));
    std::ifstream in(policyFile);
    uint32_t codecDefault = 0;
    uint32_t keymapDefault = 0;
    uint32_t count = 0;
    in >> codecDefault >> keymapDefault >> count;
    assert(codecDefault == TD_CODEC_VNI_WINDOWS);
    assert(keymapDefault == TD_EBPF_KEYMAP_EXTENDED);
    assert(count == 2U);
    std::string app;
    uint32_t keymap = 0;
    uint32_t codec = 0;
    in >> app >> keymap >> codec;
    assert(app == "appA" && keymap == TD_EBPF_KEYMAP_AUTO && codec == TD_CODEC_TCVN3);
    in >> app >> keymap >> codec;
    assert(app == "appB" && keymap == TD_EBPF_KEYMAP_EXTENDED && codec == TD_CODEC_VNI_WINDOWS);
    client.shutdown();
    std::filesystem::remove_all(directory);
    return 0;
}

int main(int argc, char** argv) {
    if (argc == 2 && std::strcmp(argv[1], "--ipc-fd=3") == 0)
        return mockDaemon();
    if (const int status = td::test::checkMockDaemon(); status != 0)
        return status;
    if (argc == 2 && std::strcmp(argv[1], "policy") == 0)
        return testPolicy();

    testBootstrap();
    const char* mode = argc == 2 ? argv[1] : "exit";
    const bool timeout = std::strcmp(mode, "timeout") == 0;
    assert(timeout || std::strcmp(mode, "exit") == 0 || std::strcmp(mode, "stuck-exit") == 0);
    assert(setenv("TD_IPC_TEST_MODE", mode, 1) == 0);
    assert(setenv("TRONGDONG_EBPF_REQUEST_TIMEOUT_MS", timeout ? "120" : "30000", 1) == 0);
    char directory[] = "/tmp/td-ipc-test.XXXXXX";
    assert(mkdtemp(directory));
    const auto marker = std::filesystem::path(directory) / "first-session";
    assert(setenv("TD_IPC_TEST_MARKER", marker.c_str(), 1) == 0);
    assert(setenv("TRONGDONG_EBPF_DAEMON_PATH", "/proc/self/exe", 1) == 0);

    auto& client = td::EbpfClient::instance();
    client.start();
    waitForDaemon(client);
    assert(!client.emitAsync(
        UINT64_MAX, 0, U"x", [](int) { assert(false); }, 0U, client.focusGeneration() + 1U));
    std::promise<int> old;
    auto oldDone = old.get_future();
    assert(client.emitAsync(client.nextRequestId(), 0, U"x",
                            [&](int value) { old.set_value(value); }));
    assert(oldDone.wait_for(8s) == std::future_status::ready);
    assert(oldDone.get() == (timeout ? -ETIMEDOUT : -ECONNRESET));

    waitForDaemon(client);
    pid_t oldPid = 0;
    assert(std::ifstream(marker.string() + ".pid") >> oldPid);
    assert(oldPid > 0);
    siginfo_t info{};
    assert(waitid(P_PID, static_cast<id_t>(oldPid), &info, WEXITED | WNOHANG | WNOWAIT) == -1 &&
           errno == ECHILD);
    std::promise<int> current;
    auto currentDone = current.get_future();
    assert(client.emitAsync(client.nextRequestId(), 0, U"y",
                            [&](int value) { current.set_value(value); }));
    assert(currentDone.wait_for(8s) == std::future_status::ready);
    assert(currentDone.get() == 42);
    for (const uint32_t level : {5U, 0U}) {
        client.setLogLevel(level);
        std::promise<int> debug;
        auto debugDone = debug.get_future();
        assert(client.emitAsync(client.nextRequestId(), 0, U"z",
                                [&](int value) { debug.set_value(value); }));
        assert(debugDone.wait_for(8s) == std::future_status::ready);
        assert(debugDone.get() == static_cast<int>(43U + level));
    }
    client.shutdown();
    assert(!client.available());
    if (std::strcmp(mode, "exit") == 0)
        testIdleDisconnect(client, marker);
    std::filesystem::remove_all(directory);
}
