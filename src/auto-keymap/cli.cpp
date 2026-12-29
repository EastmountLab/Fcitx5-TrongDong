/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "auto-keymap.hpp"
#include "install.hpp"
#include <xkbcommon/xkbcommon.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <vector>

namespace {
void usage(std::ostream& out) {
    out << "Usage: td-keymap transform INPUT [-o OUTPUT] [--report FILE]\n"
           "       td-keymap install INPUT --name trongdong_NAME [--source-layout NAME] [--report FILE]\n"
           "INPUT: XKB file, - for stdin, or layout such as us or 'de(neo)'.\n"
           "Named layouts use the installed XKB rules (evdev, pc105).\n"
           "Output defaults to stdout; --report writes TSV routes sorted by codepoint.\n"
           "Routes use Linux evdev keycodes and XKB modifier masks.\n"
           "Install registers one Wayland XKB layout for the current user, without selecting it.\n";
}

int fail(std::string_view message) {
    std::cerr << "td-keymap: " << message << '\n';
    return 1;
}

bool layoutComponent(std::string_view name) {
    return !name.empty() && name.find_first_not_of(
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == name.npos;
}

bool parseLayout(std::string_view input, std::string& layout, std::string& variant) {
    const auto open = input.find('(');
    const auto name = input.substr(0, open);
    if (!layoutComponent(name))
        return false;
    if (open != input.npos) {
        if (input.back() != ')')
            return false;
        const auto value = input.substr(open + 1, input.size() - open - 2);
        if (!layoutComponent(value))
            return false;
        variant.assign(value);
    }
    layout.assign(name);
    return true;
}

std::string compileLayout(const std::string& layout, const std::string& variant) {
    const std::unique_ptr<xkb_context, decltype(&xkb_context_unref)> context(
        xkb_context_new(XKB_CONTEXT_NO_ENVIRONMENT_NAMES), xkb_context_unref);
    if (!context)
        return {};
    const xkb_rule_names names{"evdev", "pc105", layout.c_str(), variant.c_str(), ""};
    const std::unique_ptr<xkb_keymap, decltype(&xkb_keymap_unref)> keymap(
        xkb_keymap_new_from_names(context.get(), &names, XKB_KEYMAP_COMPILE_NO_FLAGS), xkb_keymap_unref);
    if (!keymap)
        return {};
    const std::unique_ptr<char, decltype(&std::free)> text(
        xkb_keymap_get_as_string(keymap.get(), XKB_KEYMAP_FORMAT_TEXT_V1), std::free);
    return text ? std::string(text.get()) : std::string{};
}

bool writeOutput(const std::string& path, std::string_view data) {
    if (path == "-") {
        std::cout << data << std::flush;
        return static_cast<bool>(std::cout);
    }
    std::ofstream out(path, std::ios::binary);
    out << data;
    out.close();
    return static_cast<bool>(out);
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        usage(std::cout);
        return 0;
    }
    const bool install = argc > 1 && std::string_view(argv[1]) == "install";
    if (argc < 3 || (!install && std::string_view(argv[1]) != "transform")) {
        usage(std::cerr);
        return 2;
    }
    const std::string input = argv[2];
    std::string output = "-", report, name, source;
    bool outputSet = false;
    for (int i = 3; i < argc; ++i) {
        const std::string_view option = argv[i];
        if (i + 1 < argc && option == "-o" && !install && !outputSet) {
            output = argv[++i];
            outputSet = true;
        } else if (i + 1 < argc && option == "--name" && install && name.empty()) {
            name = argv[++i];
        } else if (i + 1 < argc && option == "--source-layout" && install && source.empty()) {
            source = argv[++i];
            if (source.empty())
                return fail("empty source layout");
        } else if (i + 1 < argc && option == "--report" && report.empty()) {
            report = argv[++i];
            if (report.empty())
                return fail("empty report path");
        } else {
            usage(std::cerr);
            return 2;
        }
    }
    if (install && name.empty())
        return fail("install requires --name trongdong_NAME");
    if (!report.empty() && report == output)
        return fail("keymap and report must have different output paths");

    std::string text, layout, variant;
    std::error_code pathError;
    const bool textFromName = input != "-" && parseLayout(input, layout, variant) &&
        std::filesystem::symlink_status(input, pathError).type() == std::filesystem::file_type::not_found;
    if (textFromName) {
        text = compileLayout(layout, variant);
        if (text.empty())
            return fail("cannot compile XKB layout '" + input + "'");
    } else {
        std::ifstream file;
        if (input != "-") {
            file.open(input, std::ios::binary);
            if (!file)
                return fail("cannot open input '" + input + "'");
        }
        auto& in = input == "-" ? std::cin : file;
        text.resize(td::kAutoKeymapMaxSize + 1);
        in.read(text.data(), static_cast<std::streamsize>(text.size()));
        if (in.bad() || (in.fail() && !in.eof()))
            return fail("cannot read input");
        text.resize(static_cast<std::size_t>(in.gcount()));
    }
    if (text.size() > td::kAutoKeymapMaxSize)
        return fail("input exceeds 1 MiB");

    const auto map = td::buildAutoKeymap(text);
    if (map.text.empty())
        return fail("cannot transform input: expected a supported compiled XKB keymap with one layout");
    if (install) {
        try {
            std::string sourceLayout, sourceVariant;
            if (!source.empty()) {
                if (!parseLayout(source, sourceLayout, sourceVariant))
                    return fail("invalid --source-layout");
            } else if (textFromName) {
                sourceLayout = layout;
                sourceVariant = variant;
            }
            const auto languages = td::sourceLanguages(sourceLayout, sourceVariant, text);
            if (languages.empty() && !source.empty())
                return fail("source layout has no language metadata in the XKB registry");
            if (languages.empty())
                std::cerr << "td-keymap: source language unknown; registering Vietnamese only. "
                             "Use --source-layout for a compiled keymap.\n";
            td::installAutoKeymap(map, name, languages);
        } catch (const std::exception& error) {
            return fail(error.what());
        }
        std::cout << "Installed " << name << " in the user XKB configuration; not selected.\n";
    } else if (!writeOutput(output, map.text)) {
        return fail("cannot write keymap");
    }

    if (!report.empty()) {
        std::vector<uint32_t> codepoints;
        codepoints.reserve(map.keys.size());
        for (const auto& entry : map.keys)
            codepoints.push_back(entry.first);
        std::ranges::sort(codepoints);
        std::string rows = "codepoint\tevdev\txkb_mods\n";
        for (const auto cp : codepoints) {
            const auto key = map.keys.at(cp);
            rows += std::to_string(cp) + '\t' + std::to_string(key.keycode) + '\t' +
                    std::to_string(key.mods) + '\n';
        }
        if (!writeOutput(report, rows))
            return fail("cannot write report");
    }
}
