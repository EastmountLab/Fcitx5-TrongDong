/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include <cstdint>
#include <string>
#include <memory>
#include <optional>

namespace td {
class WaylandKeymapMonitor {
public:
    WaylandKeymapMonitor();
    ~WaylandKeymapMonitor();
    WaylandKeymapMonitor(const WaylandKeymapMonitor&) = delete;
    WaylandKeymapMonitor& operator=(const WaylandKeymapMonitor&) = delete;

    bool start();
    void stop();
    [[nodiscard]] int fd() const;
    bool dispatch();
    std::optional<std::string> take();
    [[nodiscard]] std::optional<uint32_t> group() const;

private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace td
