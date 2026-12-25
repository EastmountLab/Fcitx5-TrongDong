/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#if TD_WITH_EBPF
#include "localized_option.hpp"
#include <fcitx-config/enum.h>
#include <vector>

namespace td::config {
inline constexpr auto dedicatedKeysPath = "dedicated-keys";
inline constexpr auto dedicatedKeysUri = "fcitx://config/addon/trongdong/dedicated-keys";

enum class DedicatedKey {
    Manual,
    F1,
    F2,
    F3,
    F4,
    F5,
    F6,
    F7,
    F8,
    F9,
    F10,
    F11,
    F12,
    Mute,
    VolumeDown,
    VolumeUp,
    NextTrack,
    PlayPause,
    PreviousTrack,
    Stop
};
FCITX_CONFIG_ENUM_NAME(DedicatedKey, "Manual XKB name", "F1", "F2", "F3", "F4", "F5", "F6", "F7",
                       "F8", "F9", "F10", "F11", "F12", "Mute", "Volume down", "Volume up",
                       "Next track", "Play/Pause", "Previous track", "Stop playback")

FCITX_CONFIGURATION(DedicatedKeyRow,
                    OptionWithAnnotation<DedicatedKey, fcitx::EnumAnnotation> key{
                        this, "Key", "Key", DedicatedKey::Manual};
                    TooltipOption<std::string> customName{
                        this,
                        "CustomName",
                        "XKB name",
                        "",
                        {},
                        {},
                        fcitx::ToolTipAnnotation{"Used only when Manual XKB name is selected."}};);

FCITX_CONFIGURATION(
    DedicatedKeysSettings,
    OptionWithAnnotation<std::vector<DedicatedKeyRow>, fcitx::ListDisplayOptionAnnotation> entries{
        this,
        "Entries",
        "Custom sacrificed keys",
        {},
        {},
        {},
        fcitx::ListDisplayOptionAnnotation{"Key"}};);

std::vector<DedicatedKeyRow> dedicatedKeyRows(const std::vector<std::string>&);
std::vector<std::string> dedicatedKeyNames(const std::vector<DedicatedKeyRow>&);
} // namespace td::config
#endif
