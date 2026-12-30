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
                                      built_.fill(false);
                                      backend_.clearRoutes();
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
    built_.fill(false);
    backend_.clearRoutes();
}
bool Client::ensureRoutes(Codec codec) {
    const auto index = static_cast<size_t>(codec);
    if (index >= TD_CODEC_COUNT)
        return false;
    if (built_[index])
        return true;
    if (keymap_.empty())
        return false;
    auto routes = findRoutes(keymap_, group_, codec);
    if (routes.empty())
        return false;
    built_[index] = true;
    backend_.setRoutes(codec, std::move(routes));
    return true;
}
bool Client::matchesPhysicalPress(char32_t cp, uint32_t code, bool shift, Codec codec) {
    return ensureRoutes(codec) && backend_.matchesPhysicalPress(cp, code, shift, codec);
}
bool Client::available(Codec codec) { return ensureRoutes(codec) && backend_.available(codec); }
Result Client::submit(unsigned erase, std::u32string_view text, std::vector<uint16_t>& echo,
                      Codec codec) {
    if (!ensureRoutes(codec))
        return Result::Rejected;
    return backend_.submit(erase, text, echo, codec);
}
} // namespace td::uinput
