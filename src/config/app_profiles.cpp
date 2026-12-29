/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "app_profiles.hpp"
#include "policy/codec.hpp"
#include "policy/word_file.hpp"
#include "settings.hpp"
#include <algorithm>
#include <cerrno>
#include <fcitx-config/iniparser.h>
#include "fcitx/log.hpp"
#if __has_include(<fcitx-utils/standardpaths.h>)
#include <fcitx-utils/standardpaths.h>
#else
#include <fcitx-utils/standardpath.h>
#endif
#include <filesystem>
#include <span>
#include <stdexcept>
#include <unistd.h>

namespace td::config {
namespace {
template <size_t N, size_t M>
constexpr bool matchChoices(const char* const (&ui)[N],
                            const std::array<std::string_view, M>& ids) {
    if (N != M + 1 || std::string_view(ui[0]) != "Default")
        return false;
    for (size_t i = 0; i < M; ++i)
        if (ui[i + 1] != ids[i])
            return false;
    return true;
}
static_assert(matchChoices(_ProfileMode_Names, modes));
static_assert(matchChoices(_ProfileEncoding_Names, codecNames));
static_assert(matchChoices(_ProfileToggle_Names, profileToggles));
static_assert(matchChoices(_ProfileRestore_Names, restoreModes));
#if TD_WITH_DIRECT
static_assert(matchChoices(_ProfileFallback_Names, fallbacks));
#endif
#if TD_WITH_EBPF
static_assert(matchChoices(_ProfileKeymap_Names, keymaps));
static_assert(matchChoices(_ProfileErase_Names, eraseUnits));
#endif

constexpr auto csvPath = "fcitx5/conf/trongdong-apps.csv";

std::optional<uint8_t> readChoice(const fcitx::RawConfig& row, const char* key,
                                  std::span<const std::string_view> options) {
    const auto* value = row.valueByPath(key);
    if (!value || *value == "Default")
        return {};
    const auto it = std::ranges::find(options, *value);
    if (it == options.end()) {
#if TD_WITH_EBPF
        throw std::invalid_argument(std::string("Invalid app profile ") + key);
#else
        return {};
#endif
    }
    return static_cast<uint8_t>(it - options.begin());
}

bool writeAll(int fd, std::string_view text) {
    while (!text.empty()) {
        const auto count = ::write(fd, text.data(), text.size());
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return false;
        text.remove_prefix(static_cast<size_t>(count));
    }
    return true;
}

std::filesystem::path profilesPath() {
#if __has_include(<fcitx-utils/standardpaths.h>)
    return fcitx::StandardPaths::global().userDirectory(fcitx::StandardPathsType::Config) / csvPath;
#else
    return std::filesystem::path(
               fcitx::StandardPath::global().userDirectory(fcitx::StandardPath::Type::Config)) /
           csvPath;
#endif
}

bool writeCsv(std::string_view text) {
    const auto callback = [text](int fd) { return writeAll(fd, text); };
#if __has_include(<fcitx-utils/standardpaths.h>)
    return fcitx::StandardPaths::global().safeSave(fcitx::StandardPathsType::Config, csvPath,
                                                   callback);
#else
    return fcitx::StandardPath::global().safeSave(fcitx::StandardPath::Type::Config, csvPath,
                                                  callback);
#endif
}
} // namespace

std::vector<AppProfile> profileRows(const AppProfiles& profiles) {
    std::vector<AppProfile> rows;
    rows.reserve(profiles.size());
    for (const auto& [id, prefs] : profiles) {
        auto& row = rows.emplace_back();
        row.appId.setValue(id);
        if (prefs.allowPrivateInput)
            row.allowPrivateInput.setValue(static_cast<ProfileToggle>(*prefs.allowPrivateInput + 1));
        if (prefs.mode)
            row.mode.setValue(static_cast<ProfileMode>(*prefs.mode + 1));
        if (prefs.suggestions)
            row.typing.mutableValue()->suggestions.setValue(static_cast<ProfileToggle>(*prefs.suggestions + 1));
        if (prefs.macrosAuto)
            row.typing.mutableValue()->macrosAuto.setValue(static_cast<ProfileToggle>(*prefs.macrosAuto + 1));
        if (prefs.restore)
            row.typing.mutableValue()->restore.setValue(static_cast<ProfileRestore>(*prefs.restore + 1));
        if (prefs.encoding)
            row.encoding.setValue(static_cast<ProfileEncoding>(*prefs.encoding + 1));
#if TD_WITH_DIRECT
        if (prefs.fallback)
            row.fallback.setValue(static_cast<ProfileFallback>(*prefs.fallback + 1));
#endif
#if TD_WITH_EBPF
        if (prefs.keymap)
            row.ebpf.mutableValue()->keymap.setValue(static_cast<ProfileKeymap>(*prefs.keymap + 1));
        if (prefs.erase)
            row.ebpf.mutableValue()->erase.setValue(static_cast<ProfileErase>(*prefs.erase + 1));
#endif
    }
    return rows;
}

AppProfiles profilesFromConfig(const fcitx::RawConfig& config, const AppProfiles& previous) {
    if (const auto rows = config.get("AppProfiles")) {
        AppProfiles profiles;
        rows->visitSubItems([&](const fcitx::RawConfig& row, const std::string&) {
            const auto* id = row.valueByPath("AppId");
            AppPreference profile;
            profile.mode = readChoice(row, "Mode", modes);
            profile.allowPrivateInput = readChoice(row, "AllowPrivateInput", profileToggles);
            profile.encoding = readChoice(row, "Encoding", codecNames);
#if TD_WITH_DIRECT
            profile.fallback = readChoice(row, row.valueByPath("Fallback") ? "Fallback" : "Ebpf/Fallback", fallbacks);
#endif
#if TD_WITH_EBPF
            profile.keymap = readChoice(row, "Ebpf/Keymap", keymaps);
            profile.erase = readChoice(row, "Ebpf/Erase", eraseUnits);
#endif
            profile.suggestions = readChoice(row, "Typing/Suggestions", profileToggles);
            profile.macrosAuto = readChoice(row, "Typing/MacrosAuto", profileToggles);
            profile.restore = readChoice(row, "Typing/Restore", restoreModes);
            if (!id || !profiles.try_emplace(*id, profile).second)
                throw std::invalid_argument("Missing or duplicate app ID");
            return true;
        });
        return profiles;
    }
    return previous;
}

bool restoreProfiles(fcitx::RawConfig& raw) {
    try {
        const auto path = profilesPath();
        AppProfiles profiles;
        if (std::filesystem::exists(path)) {
            profiles = readAppProfiles(readWordFile(path.string(), "App profiles"));
        }
        raw.remove("AppProfiles");
        fcitx::marshallOption(*raw.get("AppProfiles", true), profileRows(profiles));
        return true;
    } catch (const std::exception& e) {
        TD_WARN("config: app profiles not loaded: " << e.what());
        return false;
    }
}

bool saveSettings(const Settings& settings, const AppProfiles& profiles) {
    fcitx::RawConfig ini;
    settings.save(ini);
    ini.remove("AppProfiles");
    if (!writeCsv(writeAppProfiles(profiles))) {
        TD_WARN("config: could not save app profiles CSV");
        return false;
    }
    if (!fcitx::safeSaveAsIni(ini, configPath)) {
        TD_WARN("config: could not save settings INI");
        return false;
    }
    return true;
}
} // namespace td::config
