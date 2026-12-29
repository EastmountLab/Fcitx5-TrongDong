/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "addon.hpp"
#include "log.hpp"

#include <algorithm>
#include <fcitx/inputmethodmanager.h>
#include <memory>
#include <xkbcommon/xkbcommon.h>

namespace td::frontend {
namespace {
using XkbMap = std::unique_ptr<xkb_keymap, decltype(&xkb_keymap_unref)>;

XkbMap compileLayout(const std::string& value) {
    const auto invalid = [] { return XkbMap(nullptr, xkb_keymap_unref); };
    if (value.empty() || value.size() > 128 || value.find_first_not_of(
            "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != value.npos)
        return invalid();
    const auto sep = value.find('-');
    if (sep == 0 || (sep != value.npos && sep + 1 == value.size()))
        return invalid();
    const auto layout = value.substr(0, sep);
    const auto variant = sep == value.npos ? std::string{} : value.substr(sep + 1);
    const std::unique_ptr<xkb_context, decltype(&xkb_context_unref)> context(
        xkb_context_new(XKB_CONTEXT_NO_ENVIRONMENT_NAMES), xkb_context_unref);
    if (!context)
        return invalid();
    const xkb_rule_names names{"evdev", "pc105", layout.c_str(), variant.c_str(), ""};
    XkbMap map(
        xkb_keymap_new_from_names(context.get(), &names, XKB_KEYMAP_COMPILE_NO_FLAGS),
        xkb_keymap_unref);
    if (!map || xkb_keymap_num_layouts(map.get()) != 1)
        return invalid();
    return map;
}
} // namespace

std::string Addon::inputLayout() {
    return instance_->inputMethodManager().currentGroup().layoutFor("trongdong");
}

bool Addon::setInputLayout(const std::string& layout) {
    auto& manager = instance_->inputMethodManager();
    auto group = manager.currentGroup();
    auto& entries = group.inputMethodList();
    const auto entry = std::ranges::find(entries, "trongdong", &fcitx::InputMethodGroupItem::name);
    if (entry == entries.end() || (!layout.empty() && !compileLayout(layout)))
        return false;
    if (entry->layout() == layout)
        return true;
    entry->setLayout(layout);
    manager.setGroup(std::move(group));
    if (inputLayout() != layout)
        return false;
    manager.save();
    return true;
}
void Addon::scheduleUinputLayout() {
    const auto& group = instance_->inputMethodManager().currentGroup();
    if (uinputLayoutAttempt_ && uinputLayoutAttempt_->first == group.name() &&
        uinputLayoutAttempt_->second == group.layoutFor("trongdong"))
        return;

    uinput_->setFcitxRoutes({});
    if (!uinputLayoutUpdate_) {
        uinputLayoutUpdate_ = instance_->eventLoop().addDeferEvent([this](fcitx::EventSource*) {
            if (!uinput_ || !uinput_->hasWayland() || uinput_->hasOutputRoutes())
                return true;

            bool requested = false;
            instance_->inputContextManager().foreachFocused([&](fcitx::InputContext* ic) {
                const auto& s = *ic->propertyFor(&factory_);
                if (s.enabled && ic->hasFocus() && !isPrivate(*ic) &&
                    requestedMode(ic) == Mode::Uinput)
                    requested = true;
                return !requested;
            });
            if (!requested)
                return true;

            const auto& group = instance_->inputMethodManager().currentGroup();
            const auto configured = inputLayout();
            const auto attempt = std::pair(group.name(), configured);
            if (uinputLayoutAttempt_ == attempt)
                return true;
            uinputLayoutAttempt_ = attempt;

            const auto local = compileLayout(configured);
            if (auto routes = td::uinput::findRoutes(local.get(), 0); !routes.empty()) {
                uinput_->setFcitxRoutes(std::move(routes));
                TD_DEBUG("uinput: using routes from the Fcitx layout");
                updateAllModeActions();
                return true;
            }

            constexpr const char* layout = "trongdong_us";
            const auto target = compileLayout(layout);
            auto routes = td::uinput::findRoutes(target.get(), 0);
            if (routes.empty()) {
                TD_WARN("uinput: packaged layout is missing or does not support the required key routes");
                return true;
            }
            if (!setInputLayout(layout)) {
                TD_WARN("uinput: could not assign the packaged layout to the Fcitx entry");
                return true;
            }
            uinputLayoutAttempt_ = std::pair(attempt.first, std::string(layout));
            uinput_->setFcitxRoutes(std::move(routes));
            TD_DEBUG("uinput: assigned trongdong_us and using its routes");
            updateAllModeActions();
            return true;
        });
    }
    uinputLayoutUpdate_->setOneShot();
}
} // namespace td::frontend
