/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "app_profile.hpp"
#include "policy/profiles.hpp"
#include <vector>

namespace td::config {
class Settings;
std::vector<AppProfile> profileRows(const AppProfiles&);
AppProfiles profilesFromConfig(const fcitx::RawConfig&, const AppProfiles& previous);
bool restoreProfiles(fcitx::RawConfig&);
bool saveSettings(const Settings&, const AppProfiles&);
} // namespace td::config
