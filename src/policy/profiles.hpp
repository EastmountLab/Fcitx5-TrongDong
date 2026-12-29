/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "runtime.hpp"
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

struct TdEngine;

namespace td {
inline constexpr auto modes = std::to_array<std::string_view>({"Preedit", "Surrounding",
#if TD_WITH_EBPF
    "eBPF",
#endif
#if TD_WITH_UINPUT
    "uinput",
#endif
});
#if TD_WITH_DIRECT
inline constexpr std::array<std::string_view, 3> fallbacks = {"Passthrough", "Preedit",
                                                              "Surrounding"};
#endif
#if TD_WITH_EBPF
inline constexpr std::array<std::string_view, 2> keymaps = {"Auto", "Extended"};
inline constexpr std::array<std::string_view, 2> eraseUnits = {"Scalar", "Grapheme"};
#endif
inline constexpr std::array<std::string_view, 2> profileToggles = {"Off", "On"};
inline constexpr std::array<std::string_view, 3> restoreModes = {"Off", "OnCommit", "Immediate"};
struct AppPreference {
    std::optional<uint8_t> mode{}, encoding{};
#if TD_WITH_DIRECT
    std::optional<uint8_t> fallback{};
#endif
#if TD_WITH_EBPF
    std::optional<uint8_t> keymap{}, erase{};
#endif
    std::optional<uint8_t> suggestions{}, macrosAuto{}, restore{}, allowPrivateInput{};
    bool empty() const {
        return !mode && !encoding && !suggestions && !macrosAuto && !restore && !allowPrivateInput
    #if TD_WITH_DIRECT
               && !fallback
    #endif
    #if TD_WITH_EBPF
               && !keymap && !erase
    #endif
            ;
    }
    bool operator==(const AppPreference&) const = default;
};
using AppProfiles = std::map<std::string, AppPreference, std::less<>>;

AppProfiles readAppProfiles(std::string_view);
std::string writeAppProfiles(const AppProfiles&);
void updateAppProfile(AppProfiles&, std::string_view, bool encoding, std::optional<uint8_t>);
const AppProfiles& appProfiles(const TdEngine&);
#if TD_WITH_EBPF
bool ebpfConfigured(const TdEngine&);
#endif
} // namespace td
