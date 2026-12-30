/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "client.hpp"
#include <utility>

namespace td::uinput {
Client::Client(fcitx::EventLoop& loop, std::function<void()> changed)
    : loop_(loop), changed_(std::move(changed)) {
    if (!monitor_.start())
        return;
    watch_ = loop_.addIOEvent(monitor_.fd(), fcitx::IOEventFlag::In,
                              [this](fcitx::EventSourceIO* event, int, fcitx::IOEventFlags flags) {
                                  if (flags.testAny(fcitx::IOEventFlags{fcitx::IOEventFlag::Err,
                                                                        fcitx::IOEventFlag::Hup}) ||
                                      !monitor_.dispatch()) {
                                      backend_.setRoutes({});
                                      event->setEnabled(false);
                                  } else {
                                      refreshRoutes();
                                  }
                                  changed_();
                                  return true;
                              });
    refreshRoutes();
}
Client::~Client() = default;
void Client::refreshRoutes() {
    auto text = monitor_.take();
    const auto group = monitor_.group();
    if (!text && group == group_)
        return;
    if (text)
        keymap_ = std::move(*text);
    group_ = group;
    backend_.setRoutes(findRoutes(keymap_, group_));
}
bool Client::matchesPhysicalPress(char32_t cp, uint32_t code, bool shift) const {
    return backend_.matchesPhysicalPress(cp, code, shift);
}
bool Client::available() { return backend_.available(); }
Result Client::submit(unsigned erase, std::u32string_view text, std::vector<uint16_t>& echo) {
    return backend_.submit(erase, text, echo);
}
} // namespace td::uinput
