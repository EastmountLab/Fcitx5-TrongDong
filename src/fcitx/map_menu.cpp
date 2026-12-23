// SPDX-License-Identifier: GPL-3.0-or-later
#include "addon.hpp"
#include <fcitx/inputcontext.h>
#include <fcitx/inputcontextmanager.h>
#include <fcitx/userinterfacemanager.h>

namespace td::frontend {
namespace {
using config::Map;
constexpr std::array mapIds{"trongdong-map-telex", "trongdong-map-vni", "trongdong-map-viqr",
                            "trongdong-map-telex-vni", "trongdong-map-telex-vni-viqr",
#if !TD_ANDROID_CONFIG
                            "trongdong-map-custom",
#endif
};
} // namespace

void Addon::setupMapActions() {
    auto& ui = instance_->userInterfaceManager();
    mapAction_.setMenu(&mapMenu_);
    mapAction_.text = [this](InputContext*) {
        return label("Input method: ") + label(config::MapToString(*settings_.typing->map));
    };
    ui.registerAction("trongdong-map", &mapAction_);
    static_assert(mapIds.size() == std::tuple_size_v<decltype(mapChoices_)>);
    for (size_t i = 0; i < mapChoices_.size(); ++i) {
        auto& choice = mapChoices_[i];
        const auto map = static_cast<Map>(i);
        choice.setCheckable(true);
        choice.text = [this, map](InputContext*) { return label(config::MapToString(map)); };
        choice.checked = [this, map](InputContext*) { return *settings_.typing->map == map; };
        choice.click = [this, map](InputContext* ic) { setInputMap(ic, map); };
        if (map == Map::Custom) {
            choice.detail = [this](InputContext*) -> std::string {
                return settings_.customKeymap->bindings->empty() ? label("Custom input map not configured") : "";
            };
        }
        ui.registerAction(mapIds[i], &choice);
        mapMenu_.addAction(&choice);
    }
}

void Addon::updateMapActions(InputContext& ic) {
    mapAction_.update(&ic);
    for (auto& choice : mapChoices_) {
        choice.update(&ic);
    }
}

void Addon::setInputMap(InputContext* ic, Map map) {
    if (!ic || !ic->hasFocus() || map == *settings_.typing->map ||
        (map == Map::Custom && settings_.customKeymap->bindings->empty())) {
        return;
    }
    const auto& context = *ic->propertyFor(&factory_);
    if (!context.enabled || context.applying) {
        return;
    }
    // Finish composition with the old keymap before replacing the global map.
    instance_->inputContextManager().foreachFocused([this](InputContext* focused) {
        auto& s = *focused->propertyFor(&factory_);
        if (s.enabled && !s.applying) {
            settleHeldLiteral(*focused, s);
            deliver(*focused, s, TD_SETTLE);
        }
        return true;
    });
    fcitx::RawConfig change;
    change.setValueByPath("Typing/InputMethod", config::MapToString(map));
    if (loadSettings(change)) {
        persistSettings();
    }
}
} // namespace td::frontend
