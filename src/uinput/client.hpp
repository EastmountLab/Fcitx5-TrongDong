/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "backend.hpp"
#include "daemon/wayland-keymap-monitor.hpp"
#include "routes.hpp"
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
    void refreshRoutes();
    fcitx::EventLoop& loop_;
    std::function<void()> changed_;
    WaylandKeymapMonitor monitor_;
    std::unique_ptr<fcitx::EventSourceIO> watch_;
    std::string keymap_;
    std::optional<uint32_t> group_;
    Backend backend_;
};
} // namespace td::uinput
