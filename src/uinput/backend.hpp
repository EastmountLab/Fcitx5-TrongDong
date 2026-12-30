/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "routes.hpp"
#include <array>
#include <mutex>
#include <vector>
namespace td::uinput {
class Backend final {
  public:
    Backend();
    ~Backend();
    Backend(const Backend&) = delete;
    Backend& operator=(const Backend&) = delete;
    void setRoutes(Codec codec, Routes routes);
    void clearRoutes();
    bool available(Codec codec);
    bool matchesPhysicalPress(char32_t cp, uint32_t xkbCode, bool shift, Codec codec) const;
    Result submit(unsigned erase, std::u32string_view text, std::vector<uint16_t>& echo,
                  Codec codec);

  private:
    void start();
    void stop();
    mutable std::recursive_mutex mutex_;
    std::array<Routes, TD_CODEC_COUNT> routes_{};
    Region* region_ = nullptr;
    pid_t child_ = -1;
    bool startAttempted_ = false;
};
} // namespace td::uinput
