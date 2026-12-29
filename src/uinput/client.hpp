/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "routes.hpp"
#include "daemon/wayland-keymap-monitor.hpp"
#include <fcitx-utils/event.h>
#include <functional>
#include <memory>
#include <vector>

namespace td::uinput {
class Client {
public:
    Client(fcitx::EventLoop& loop, std::function<void()> changed);
    ~Client();
    bool available();
    bool matchesPhysicalPress(char32_t cp, uint32_t xkbCode, bool shift) const;
    Result submit(unsigned erase, std::u32string_view text, std::vector<uint16_t>& echo);
private:
    void updateWorker();
    void refreshRoutes();
    void start();
    void stop();
    fcitx::EventLoop& loop_;
    std::function<void()> changed_;
    WaylandKeymapMonitor monitor_;
    std::unique_ptr<fcitx::EventSourceIO> watch_;
    std::string keymap_;
    std::optional<uint32_t> group_;
    Routes compositorRoutes_;
    Region* region_ = nullptr;
    pid_t child_ = -1;
    bool startAttempted_ = false;
};
} // namespace td::uinput
