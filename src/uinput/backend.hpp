/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "routes.hpp"
#include <mutex>
#include <vector>
namespace td::uinput {
class Backend final {
  public:
    Backend();
    ~Backend();
    Backend(const Backend&) = delete;
    Backend& operator=(const Backend&) = delete;
    void setRoutes(Routes routes);
    bool available();
    bool matchesPhysicalPress(char32_t cp, uint32_t xkbCode, bool shift) const;
    Result submit(unsigned erase, std::u32string_view text, std::vector<uint16_t>& echo);

  private:
    void start();
    void stop();
    mutable std::recursive_mutex mutex_;
    Routes routes_;
    Region* region_ = nullptr;
    pid_t child_ = -1;
    bool startAttempted_ = false;
};
} // namespace td::uinput
