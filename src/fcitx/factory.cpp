/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "addon.hpp"
#include <fcitx/addonfactory.h>
#include <fcitx/addonmanager.h>

namespace {
class Factory final : public fcitx::AddonFactory {
    fcitx::AddonInstance* create(fcitx::AddonManager* manager) override {
        return new td::frontend::Addon(manager->instance());
    }
};
} // namespace
FCITX_ADDON_FACTORY(Factory)
