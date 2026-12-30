/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "backend.hpp"
#include "daemon/wayland-keymap-monitor.hpp"
#include <atomic>
#include <optional>
#include <string>
#include <thread>
namespace td::uinput {
class StandaloneClient final {
  public:
    StandaloneClient();
    ~StandaloneClient();
    bool available();
    bool matchesPhysicalPress(char32_t cp, uint32_t code, bool shift) const;
    Result submit(unsigned erase, std::u32string_view text, std::vector<uint16_t>& echo);

  private:
    void refreshRoutes();
    void run();
    WaylandKeymapMonitor monitor_;
    Backend backend_;
    std::string keymap_;
    std::optional<uint32_t> group_;
    std::atomic<bool> stopping_{false};
    std::thread watcher_;
};
} // namespace td::uinput
