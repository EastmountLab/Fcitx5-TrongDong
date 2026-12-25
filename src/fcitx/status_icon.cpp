/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "status_icon.hpp"
#if !TD_ANDROID_CONFIG
#include <fcitx-utils/misc.h>
#if __has_include(<fcitx-utils/standardpaths.h>)
#include <fcitx-utils/standardpaths.h>
#else
#include <fcitx-utils/standardpath.h>
#endif
#include <array>
#include <cerrno>
#include <filesystem>
#include <fstream>
#include <unistd.h>

namespace td::frontend {
std::string_view statusIconName(config::IconStyle style) {
    switch (style) {
    case config::IconStyle::DrumMono: return "fcitx-trongdong-mono";
    case config::IconStyle::LetterV: return "fcitx-trongdong-v";
    default: return "fcitx-trongdong";
    }
}

std::string exportFlatpakStatusIcon(config::IconStyle style) {
    if (!fcitx::isInFlatpak())
        return {};
#if __has_include(<fcitx-utils/standardpaths.h>)
    const auto& paths = fcitx::StandardPaths::global();
    constexpr auto data = fcitx::StandardPathsType::Data;
#else
    const auto& paths = fcitx::StandardPath::global();
    constexpr auto data = fcitx::StandardPath::Type::Data;
#endif
    const auto filename = std::string(statusIconName(style)) + ".svg";
    const std::filesystem::path userData = paths.userDirectory(data);
    if (!userData.is_absolute())
        return {};
    // The Flatpak extension's icon directory is private to the sandbox.
    // SNI consumers run on the host, but can read the app's per-user data.
    const auto source = paths.locate(data, "icons/hicolor/scalable/status/" + filename);
    const std::string relative = "trongdong/status-icons/" + filename;
    if (source.empty())
        return {};
    std::ifstream stream(source, std::ios::binary);
    std::array<char, 8192> bytes{};
    stream.read(bytes.data(), bytes.size());
    const auto size = stream.gcount();
    if (!stream.eof() || stream.bad() || size <= 0)
        return {};
    const auto write = [&bytes, size](int fd) {
        auto left = std::string_view(bytes.data(), static_cast<size_t>(size));
        while (!left.empty()) {
            const auto n = ::write(fd, left.data(), left.size());
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0)
                return false;
            left.remove_prefix(static_cast<size_t>(n));
        }
        return true;
    };
    if (!paths.safeSave(data, relative, write))
        return {};
    return (userData / relative).string();
}
} // namespace td::frontend
#endif
