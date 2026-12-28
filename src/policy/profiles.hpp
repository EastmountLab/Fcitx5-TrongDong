/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

struct TdEngine;

namespace td {
#if TD_WITH_EBPF
inline constexpr std::array<std::string_view, 3> modes = {"Preedit", "Surrounding", "eBPF"};
inline constexpr std::array<std::string_view, 3> fallbacks = {"Passthrough", "Preedit",
                                                              "Surrounding"};
inline constexpr std::array<std::string_view, 2> keymaps = {"Auto", "Extended"};
inline constexpr std::array<std::string_view, 2> eraseUnits = {"Scalar", "Grapheme"};
#else
inline constexpr std::array<std::string_view, 2> modes = {"Preedit", "Surrounding"};
#endif
inline constexpr std::array<std::string_view, 2> profileToggles = {"Off", "On"};
inline constexpr std::array<std::string_view, 3> restoreModes = {"Off", "OnCommit", "Immediate"};
struct AppPreference {
#if TD_WITH_EBPF
    std::optional<uint8_t> mode{}, encoding{}, fallback{}, keymap{}, erase{};
#else
    std::optional<uint8_t> mode{}, encoding{};
#endif
    std::optional<uint8_t> suggestions{}, macrosAuto{}, restore{}, allowPrivateInput{};
    bool empty() const {
        return !mode && !encoding && !suggestions && !macrosAuto && !restore && !allowPrivateInput
    #if TD_WITH_EBPF
               && !fallback && !keymap && !erase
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
