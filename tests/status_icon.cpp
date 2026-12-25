/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "fcitx/status_icon.hpp"
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <sys/stat.h>

#define CHECK(x)                                                                    \
    do {                                                                            \
        if (!(x)) {                                                                 \
            std::cerr << "Icon export check failed: " << #x << '\n';                \
            return 1;                                                               \
        }                                                                           \
    } while (false)

int main() {
    namespace fs = std::filesystem;
    using td::config::IconStyle;
    using td::frontend::exportStatusIcon;
    using td::frontend::statusIconName;
    for (const auto* invalid : {"", ".", "..", "../mine", "/tmp/mine", "two words", "mine.svg"})
        CHECK(statusIconName(IconStyle::Custom, invalid) == "fcitx-trongdong");
    CHECK(statusIconName(IconStyle::Custom, "org.example.TrongDong-Mono") == "org.example.TrongDong-Mono");
    CHECK(statusIconName(IconStyle::LetterV, "my-trongdong") == "fcitx-trongdong-v");
    CHECK(exportStatusIcon("../my-trongdong").empty());
    CHECK(exportStatusIcon("missing-icon").empty());

    const auto* env = std::getenv("XDG_DATA_HOME");
    CHECK(env);
    const fs::path root(env);
    const auto source = root / "icons/hicolor/scalable/status";
    // Exercise a larger custom SVG than the old fixed 8 KiB built-in buffer.
    const std::string svg = "<svg xmlns=\"http://www.w3.org/2000/svg\"><!--" +
                            std::string(18000, 'a') + "--></svg>";
    std::ofstream(source / "bigger.svg") << svg;
    const auto path = exportStatusIcon("bigger");
    CHECK(fs::path(path) == root / "trongdong/status-icons/bigger.svg");
    std::ifstream input(path, std::ios::binary);
    const std::string data{std::istreambuf_iterator<char>(input), {}};
    CHECK(data == svg);

    std::ofstream(source / "too-large.svg") << std::string(300000, 'a');
    CHECK(exportStatusIcon("too-large").empty());
    CHECK(::mkfifo((source / "fifo.svg").c_str(), 0600) == 0);
    CHECK(exportStatusIcon("fifo").empty());
}
