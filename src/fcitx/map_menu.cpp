/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "addon.hpp"
#include <fcitx/inputcontext.h>
#include <fcitx/userinterfacemanager.h>

namespace td::frontend {
namespace {
using config::Map;
constexpr std::array mapIds{"trongdong-map-simple-telex", "trongdong-map-vni",
                            "trongdong-map-viqr", "trongdong-map-telex-vni",
                            "trongdong-map-telex-vni-viqr", "trongdong-map-custom",
                            "trongdong-map-telex"};
constexpr std::array mapMenuOrder{Map::SimpleTelex, Map::Telex, Map::VNI, Map::VIQR,
                                  Map::TelexVni, Map::TelexVniViqr, Map::Custom};
} // namespace

void Addon::setupMapActions() {
    auto& ui = instance_->userInterfaceManager();
    mapAction_.setMenu(&mapMenu_);
    mapAction_.iconName = menuIcon("input-keyboard", "document-edit");
    mapAction_.text = [this](InputContext*) {
        return label("Input method: ") + label(config::MapToString(*settings_.typing->map));
    };
    ui.registerAction("trongdong-map", &mapAction_);
    static_assert(mapIds.size() == std::tuple_size_v<decltype(mapChoices_)>);
    for (size_t i = 0; i < mapChoices_.size(); ++i) {
        auto& choice = mapChoices_[i];
        const auto map = static_cast<Map>(i);
        choice.iconName = map == Map::Custom ? menuIcon("configure", "document-edit") : mapAction_.iconName;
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
    }
    for (const auto map : mapMenuOrder)
        mapMenu_.addAction(&mapChoices_[static_cast<size_t>(map)]);
}

void Addon::updateMapActions(InputContext& ic) {
    mapAction_.update(&ic);
    for (auto& choice : mapChoices_) {
        choice.update(&ic);
    }
}

void Addon::setInputMap(InputContext* ic, Map map) {
    if (map == *settings_.typing->map ||
        (map == Map::Custom && settings_.customKeymap->bindings->empty())) {
        return;
    }
    setMenuOption(ic, "Typing/InputMethod", config::MapToString(map));
}
} // namespace td::frontend
