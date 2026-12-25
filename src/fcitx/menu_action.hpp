/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include <fcitx/action.h>
#include <functional>
#include <string>

namespace td::frontend {
using fcitx::Action;
using fcitx::InputContext;

constexpr const char* menuIcon(const char* desktop, const char* android) {
    return TD_ANDROID_CONFIG ? android : desktop;
}

inline constexpr auto defaultMenuIcon = menuIcon("edit-undo", "document-edit");

class ModeAction final : public Action {
  public:
    std::function<std::string(InputContext*)> text;
    std::function<std::string(InputContext*)> detail;
    std::function<bool(InputContext*)> checked;
    std::function<void(InputContext*)> click;
    const char* iconName = "";

    std::string shortText(InputContext* ic) const override { return text ? text(ic) : ""; }
    std::string longText(InputContext* ic) const override { return detail ? detail(ic) : ""; }
    std::string icon(InputContext*) const override { return iconName; }
    bool isChecked(InputContext* ic) const override { return checked && checked(ic); }
    void activate(InputContext* ic) override {
        if (click) {
            click(ic);
        }
    }
};

} // namespace td::frontend
