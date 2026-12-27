/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "export.h"
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace td {

struct EbpfClientRegion;

/* Addon-side IPC and lifecycle client for trongdongd. */
class TD_EXPORT EbpfClient final {
  public:
    using Completion = std::function<void(int)>;
    static EbpfClient& instance();

    /* Start the daemon lifecycle thread and request a daemon.  Safe to
     * call repeatedly; returns immediately. */
    void start();
    bool available();
    [[nodiscard]] uint64_t focusGeneration();
    std::string focusedApp();
    void setActive(bool active);
    [[nodiscard]] uint64_t nextRequestId();
    bool emitAsync(uint64_t requestId, size_t count, std::u32string text, Completion done,
                   uint32_t keymapMode = 0U,
                   std::optional<uint64_t> expectedFocus = std::nullopt);
    void cancel(uint64_t requestId);
    void setRebindPolicy(int preset, const std::vector<std::string>& keys);
    void setKeymapPolicy(uint32_t defaultMode,
                         const std::vector<std::pair<std::string, uint8_t>>& apps,
                         uint32_t layout = 0U);
    void shutdown();

    EbpfClient(const EbpfClient&) = delete;
    EbpfClient& operator=(const EbpfClient&) = delete;
    EbpfClient(EbpfClient&&) = delete;
    EbpfClient& operator=(EbpfClient&&) = delete;

  private:
    struct Outstanding {
        std::weak_ptr<EbpfClientRegion> region;
        uint32_t slot = 0;
        uint64_t id = 0;
        uint64_t seq = 0;
        uint64_t deadlineMs = 0;
        bool completed = false;
        Completion done;
    };

    EbpfClient();
    ~EbpfClient();

    bool attachLocked(int socket, int fd, pid_t child);
    void detachLocked();
    bool daemonAliveLocked() const;
    void publishPolicyLocked();
    void publishActiveLocked();
    void startThreadsLocked();
    void lifecycleLoop();
    void completionLoop();
    bool spawnDaemon();
    bool retireChild();
    void invokeCallbacks(std::vector<std::pair<Completion, int>>& callbacks);

    std::mutex mutex_;
    std::condition_variable cv_;
    std::shared_ptr<EbpfClientRegion> region_;
    std::unordered_map<uint64_t, Outstanding> outstanding_;
    std::thread lifecycleThread_;
    std::thread completionThread_;
    bool started_ = false;
    bool stopping_ = false;
    bool desiredRunning_ = false;
    std::atomic<bool> active_{false};
    std::atomic<uint64_t> nextId_{1};
    uint64_t nextSeq_ = 1;
    uint32_t nextSlot_ = 0;
    int policyPreset_ = 0;
    std::vector<std::string> policyKeys_;
    uint32_t keymapDefault_ = 0U;
    uint32_t keymapLayout_ = 0U;
    std::vector<std::pair<std::string, uint8_t>> keymapApps_;
    std::atomic<pid_t> spawnedPid_{0};
};
} // namespace td
