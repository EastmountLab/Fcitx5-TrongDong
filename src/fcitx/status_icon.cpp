/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "status_icon.hpp"
#if !TD_ANDROID_CONFIG
#include <fcitx-utils/unixfd.h>
#if __has_include(<fcitx-utils/standardpaths.h>)
#include <fcitx-utils/standardpaths.h>
#else
#include <fcitx-utils/standardpath.h>
#endif
#include <array>
#include <cerrno>
#include <filesystem>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace td::frontend {
namespace {
constexpr std::string_view iconInitial = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
constexpr std::string_view iconChars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-";
constexpr size_t maxIconBytes = 256 * 1024;

bool validIconName(std::string_view name) {
    return !name.empty() && name.size() <= 128 &&
           iconInitial.find(name.front()) != std::string_view::npos &&
           name.find_first_not_of(iconChars) == std::string_view::npos &&
           !name.ends_with(".svg") && !name.ends_with(".png") && !name.ends_with(".xpm");
}
} // namespace

std::string_view statusIconName(config::IconStyle style, std::string_view custom) {
    switch (style) {
    case config::IconStyle::DrumMono: return "fcitx-trongdong-mono";
    case config::IconStyle::LetterV: return "fcitx-trongdong-v";
    case config::IconStyle::Custom:
        if (validIconName(custom))
            return custom;
        break;
    case config::IconStyle::Original: break;
    }
    return "fcitx-trongdong";
}

std::string exportStatusIcon(std::string_view name) {
    if (!validIconName(name))
        return {};
#if __has_include(<fcitx-utils/standardpaths.h>)
    const auto& paths = fcitx::StandardPaths::global();
    constexpr auto data = fcitx::StandardPathsType::Data;
#else
    const auto& paths = fcitx::StandardPath::global();
    constexpr auto data = fcitx::StandardPath::Type::Data;
#endif
    const auto filename = std::string(name) + ".svg";
    const std::filesystem::path userData = paths.userDirectory(data);
    if (!userData.is_absolute())
        return {};
    // The Flatpak extension's icon directory is private to the sandbox.
    // SNI consumers run on the host, but can read the app's per-user data.
    const auto source = paths.locate(data, "icons/hicolor/scalable/status/" + filename);
    const std::string relative = "trongdong/status-icons/" + filename;
    if (source.empty())
        return {};
    auto input = fcitx::UnixFD::own(::open(source.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC));
    struct stat info {};
    if (!input.isValid() || ::fstat(input.fd(), &info) != 0 || !S_ISREG(info.st_mode) ||
        info.st_size <= 0 || static_cast<size_t>(info.st_size) > maxIconBytes)
        return {};
    std::string bytes;
    bytes.reserve(static_cast<size_t>(info.st_size));
    std::array<char, 4096> buffer;
    for (;;) {
        const auto n = ::read(input.fd(), buffer.data(), buffer.size());
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 || bytes.size() + static_cast<size_t>(n) > maxIconBytes)
            return {};
        if (n == 0)
            break;
        bytes.append(buffer.data(), static_cast<size_t>(n));
    }
    if (bytes.empty())
        return {};
    const auto write = [&bytes](int fd) {
        auto left = std::string_view(bytes);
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
