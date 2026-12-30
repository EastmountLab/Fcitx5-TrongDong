/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "standalone.hpp"
#include "routes.hpp"
#include <poll.h>
namespace td::uinput {
StandaloneClient::StandaloneClient() {
    if (!monitor_.start())
        return;
    refreshRoutes();
    watcher_ = std::thread(&StandaloneClient::run, this);
}
StandaloneClient::~StandaloneClient() {
    stopping_.store(true, std::memory_order_release);
    if (watcher_.joinable())
        watcher_.join();
}
void StandaloneClient::refreshRoutes() {
    auto text = monitor_.take();
    const auto group = monitor_.group();
    if (!text && group == group_)
        return;
    if (text)
        keymap_ = std::move(*text);
    group_ = group;
    backend_.setRoutes(findRoutes(keymap_, group_));
}
void StandaloneClient::run() {
    while (!stopping_.load(std::memory_order_acquire)) {
        const int fd = monitor_.fd();
        if (fd < 0)
            return;
        pollfd event{fd, POLLIN, 0};
        const int result = poll(&event, 1, 200);
        if (result < 0)
            continue;
        if (result > 0 && (event.revents & (POLLIN | POLLERR | POLLHUP))) {
            if (!monitor_.dispatch())
                return;
            refreshRoutes();
        }
    }
}
bool StandaloneClient::available() { return backend_.available(); }
bool StandaloneClient::matchesPhysicalPress(char32_t cp, uint32_t code, bool shift) const {
    return backend_.matchesPhysicalPress(cp, code, shift);
}
Result StandaloneClient::submit(unsigned erase, std::u32string_view text,
                                std::vector<uint16_t>& echo) {
    return backend_.submit(erase, text, echo);
}
} // namespace td::uinput
