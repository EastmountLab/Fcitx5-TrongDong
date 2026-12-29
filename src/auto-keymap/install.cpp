/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "install.hpp"

#include <xkbcommon/xkbcommon-keysyms.h>
#include <xkbcommon/xkbcommon.h>
#include <xkbcommon/xkbregistry.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <utility>
#include <stdexcept>
#include <sys/file.h>
#include <unistd.h>
#include <vector>

namespace td {
namespace {
namespace fs = std::filesystem;

constexpr std::array components{
    std::pair{"keycodes", "keycodes"}, std::pair{"types", "types"},
    std::pair{"compatibility", "compat"}, std::pair{"symbols", "symbols"},
};

fs::path xkbHome() {
    if (const char* config = std::getenv("XDG_CONFIG_HOME"); config && fs::path(config).is_absolute())
        return fs::path(config) / "xkb";
    if (const char* home = std::getenv("HOME"); home && fs::path(home).is_absolute())
        return fs::path(home) / ".config/xkb";
    throw std::runtime_error("set an absolute XDG_CONFIG_HOME or HOME");
}

bool present(const fs::path& path) {
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    if (status.type() == fs::file_type::not_found)
        return false;
    if (ec)
        throw fs::filesystem_error("cannot inspect", path, ec);
    return true;
}

std::string readExisting(const fs::path& path, std::string defaults) {
    if (!present(path))
        return defaults;
    if (!fs::is_regular_file(fs::symlink_status(path)) || fs::file_size(path) > kAutoKeymapMaxSize)
        throw std::runtime_error("not a regular XKB config file of at most 1 MiB: " + path.string());
    std::ifstream input(path, std::ios::binary);
    std::string text(kAutoKeymapMaxSize + 1, '\0');
    input.read(text.data(), static_cast<std::streamsize>(text.size()));
    if (input.bad() || !input.eof())
        throw std::runtime_error("cannot read " + path.string());
    text.resize(static_cast<std::size_t>(input.gcount()));
    return text;
}

void writeFile(const fs::path& path, std::string_view text) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << text;
    out.close();
    if (!out)
        throw std::runtime_error("cannot write " + path.string());
}

std::string section(std::string_view map, std::string_view kind) {
    const std::string prefix = "\nxkb_" + std::string(kind) + ' ';
    const auto start = map.find(prefix);
    const auto body = start == map.npos ? map.npos : map.find("\n", start + 1);
    const auto end = body == map.npos ? map.npos : map.find("\n};", body + 1);
    if (end == map.npos)
        throw std::runtime_error("cannot serialize XKB component " + std::string(kind));
    std::string text = "default xkb_" + std::string(kind) + " \"basic\" {";
    auto content = map.substr(body, end - body);
    if (kind == "symbols") {
        // The system rules may append inet(evdev). Restore the generated
        // symbol lists in full after inet, including intentionally empty levels.
        while (!content.empty()) {
            const auto eol = content.find('\n', 1);
            const auto line = content.substr(0, eol);
            if (const auto first = line.find_first_not_of(" \t\n"); first != line.npos &&
                line.substr(first).starts_with("key <")) {
                text += line.substr(0, first);
                text += "replace ";
                text += line.substr(first);
            } else {
                text += line;
            }
            if (eol == content.npos)
                break;
            content.remove_prefix(eol);
        }
        // NoSymbol is a merge hole in XKB. VoidSymbol keeps a generated empty
        // level from inheriting an inet symbol when the rules are loaded.
        for (auto at = text.find("NoSymbol"); at != text.npos; at = text.find("NoSymbol", at + 10U))
            text.replace(at, 8U, "VoidSymbol");
    } else {
        text += content;
    }
    text += "\n};\n";
    return text;
}

void validate(const fs::path& staged, const fs::path& root, const WaylandKeymap& map,
              const std::string& name) {
    const std::unique_ptr<xkb_context, decltype(&xkb_context_unref)> context(
        xkb_context_new(static_cast<xkb_context_flags>(XKB_CONTEXT_NO_DEFAULT_INCLUDES |
                                                      XKB_CONTEXT_NO_ENVIRONMENT_NAMES)),
        xkb_context_unref);
    if (!context || !xkb_context_include_path_append(context.get(), staged.c_str()) ||
        !xkb_context_include_path_append(context.get(), root.c_str()) ||
        !xkb_context_include_path_append_default(context.get()))
        throw std::runtime_error("cannot initialize XKB verification");

    const xkb_rule_names names{"evdev", "pc105", name.c_str(), "", ""};
    const std::unique_ptr<xkb_keymap, decltype(&xkb_keymap_unref)> keymap(
        xkb_keymap_new_from_names(context.get(), &names, XKB_KEYMAP_COMPILE_NO_FLAGS), xkb_keymap_unref);
    const std::unique_ptr<xkb_state, decltype(&xkb_state_unref)> state(
        keymap ? xkb_state_new(keymap.get()) : nullptr, xkb_state_unref);
    if (!state || xkb_keymap_num_layouts(keymap.get()) != 1U)
        throw std::runtime_error("generated layout cannot be compiled with the installed evdev rules");
    const std::unique_ptr<xkb_keymap, decltype(&xkb_keymap_unref)> expected(
        xkb_keymap_new_from_buffer(context.get(), map.text.data(), map.text.size(),
                                   XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS),
        xkb_keymap_unref);
    const std::unique_ptr<xkb_state, decltype(&xkb_state_unref)> reference(
        expected ? xkb_state_new(expected.get()) : nullptr, xkb_state_unref);
    if (!reference || xkb_keymap_min_keycode(keymap.get()) != xkb_keymap_min_keycode(expected.get()) ||
        xkb_keymap_max_keycode(keymap.get()) != xkb_keymap_max_keycode(expected.get()))
        throw std::runtime_error("installed rules would change the generated keycode range");
    constexpr xkb_mod_mask_t locks = 2U | 16U;
    for (xkb_mod_mask_t mods = 0; mods < 256; ++mods) {
        xkb_state_update_mask(state.get(), mods & ~locks, 0, mods & locks, 0, 0, 0);
        xkb_state_update_mask(reference.get(), mods & ~locks, 0, mods & locks, 0, 0, 0);
        for (auto key = xkb_keymap_min_keycode(expected.get());
             key <= xkb_keymap_max_keycode(expected.get()); ++key) {
            const auto before = xkb_state_key_get_one_sym(reference.get(), key);
            const auto after = xkb_state_key_get_one_sym(state.get(), key);
            const auto consumed = xkb_state_key_get_consumed_mods2(state.get(), key, XKB_CONSUMED_MODE_XKB) ^
                                  xkb_state_key_get_consumed_mods2(reference.get(), key, XKB_CONSUMED_MODE_XKB);
            const bool empty = before == XKB_KEY_NoSymbol && after == XKB_KEY_VoidSymbol;
            if (!empty && (before != after || (consumed & mods) != 0))
                throw std::runtime_error("installed rules would change generated keycode " +
                                         std::to_string(key) + " with modifiers " + std::to_string(mods));
        }
    }
    for (const auto& [cp, route] : map.keys) {
        xkb_state_update_mask(state.get(), route.mods, 0, 0, 0, 0, 0);
        if (xkb_state_key_get_utf32(state.get(), route.keycode + 8U) != cp)
            throw std::runtime_error("installed rules would change key route for codepoint " +
                                     std::to_string(cp));
    }
}

struct DirectoryLock {
    int fd;
    ~DirectoryLock() {
        if (fd >= 0)
            close(fd);
    }
};

struct Staging {
    fs::path path;
    ~Staging() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

std::string insertLayout(std::string xml, const std::string& name,
                         const std::vector<std::string>& languages) {
    std::string tags = "<iso639Id>vie</iso639Id>";
    for (const auto& code : languages) {
        if (code != "vie" && code.size() == 3 &&
            code.find_first_not_of("abcdefghijklmnopqrstuvwxyz") == code.npos)
            tags += "<iso639Id>" + code + "</iso639Id>";
    }
    const std::string row = "    <layout><configItem><name>" + name +
        "</name><shortDescription>vi</shortDescription><description>Trống Đồng (" + name +
        ")</description><languageList>" + tags + "</languageList></configItem></layout>\n";
    const auto close = xml.rfind("</layoutList>");
    if (close != xml.npos) {
        xml.insert(close, row);
    } else {
        const auto registry = xml.rfind("</xkbConfigRegistry>");
        if (registry == xml.npos || xml.find("<layoutList") != xml.npos)
            throw std::runtime_error("cannot extend existing XKB registry");
        xml.insert(registry, "  <layoutList>\n" + row + "  </layoutList>\n");
    }
    return xml;
}
} // namespace

std::vector<std::string> sourceLanguages(std::string_view layout, std::string_view variant,
                                         std::string_view compiled) {
    std::string description;
    if (layout.empty()) {
        const std::unique_ptr<xkb_context, decltype(&xkb_context_unref)> context(
            xkb_context_new(XKB_CONTEXT_NO_DEFAULT_INCLUDES), xkb_context_unref);
        const std::unique_ptr<xkb_keymap, decltype(&xkb_keymap_unref)> keymap(
            context ? xkb_keymap_new_from_buffer(context.get(), compiled.data(), compiled.size(),
                                                 XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS)
                    : nullptr, xkb_keymap_unref);
        if (const auto* name = keymap ? xkb_keymap_layout_get_name(keymap.get(), 0) : nullptr)
            description = name;
        if (description.empty())
            return {};
    }

    const std::unique_ptr<rxkb_context, decltype(&rxkb_context_unref)> registry(
        rxkb_context_new(RXKB_CONTEXT_LOAD_EXOTIC_RULES), rxkb_context_unref);
    if (!registry || !rxkb_context_parse(registry.get(), "evdev"))
        return {};
    auto codes = [](rxkb_layout* item) {
        std::vector<std::string> result;
        for (auto* code = rxkb_layout_get_iso639_first(item); code; code = rxkb_iso639_code_next(code))
            if (const char* value = rxkb_iso639_code_get_code(code); value)
                result.emplace_back(value);
        std::ranges::sort(result);
        result.erase(std::unique(result.begin(), result.end()), result.end());
        return result;
    };
    auto baseCodes = [&](std::string_view name) {
        for (auto* item = rxkb_layout_first(registry.get()); item; item = rxkb_layout_next(item))
            if (const auto* id = rxkb_layout_get_name(item);
                id && name == id && !rxkb_layout_get_variant(item))
                return codes(item);
        return std::vector<std::string>{};
    };
    std::optional<std::vector<std::string>> inferred;
    for (auto* item = rxkb_layout_first(registry.get()); item; item = rxkb_layout_next(item)) {
        const auto* id = rxkb_layout_get_name(item);
        const auto* var = rxkb_layout_get_variant(item);
        const auto* label = rxkb_layout_get_description(item);
        if (!id)
            continue;
        if (!layout.empty() && (layout != id || variant != (var ? var : "")))
            continue;
        if (layout.empty() && (!label || description != label))
            continue;
        auto found = codes(item);
        if (found.empty() && var)
            found = baseCodes(id);
        if (!layout.empty())
            return found;
        if (inferred && *inferred != found)
            return {};
        inferred = std::move(found);
    }
    return inferred.value_or(std::vector<std::string>{});
}

void installAutoKeymap(const WaylandKeymap& map, std::string_view requested,
                       const std::vector<std::string>& languages) {
    constexpr std::string_view nameChars = "abcdefghijklmnopqrstuvwxyz0123456789_";
    if (!requested.starts_with("trongdong_") || requested.size() < 11U ||
        requested.size() > 48U || requested.find_first_not_of(nameChars) != requested.npos)
        throw std::runtime_error("layout name must start with trongdong_ and contain only a-z, 0-9 or _");

    const std::string name(requested);
    const auto root = xkbHome();
    fs::create_directories(root);
    const DirectoryLock lock{open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    if (lock.fd < 0 || flock(lock.fd, LOCK_EX | LOCK_NB) != 0)
        throw std::runtime_error("cannot lock user XKB directory for installation");
    auto pattern = (root / ".td-keymap-XXXXXX").string();
    if (!mkdtemp(pattern.data()))
        throw std::runtime_error("cannot stage layout in " + root.string());
    const Staging staged{pattern};
    const fs::path rulesPath = "rules/evdev", xmlPath = "rules/evdev.xml";
    const auto rules = readExisting(root / rulesPath, "! include %S/evdev\n");
    const auto xml = readExisting(root / xmlPath,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE xkbConfigRegistry SYSTEM \"xkb.dtd\">\n"
        "<xkbConfigRegistry version=\"1.1\">\n</xkbConfigRegistry>\n");
    if (rules.find(name + "(basic)") != rules.npos ||
        xml.find("<name>" + name + "</name>") != xml.npos)
        throw std::runtime_error("layout name already registered: " + name);
    std::vector<fs::path> files;
    for (const auto& [kind, folder] : components) {
        const auto relative = fs::path(folder) / name;
        if (present(root / relative))
            throw std::runtime_error("layout component already exists: " + relative.string());
        writeFile(staged.path / relative, section(map.text, kind));
        files.push_back(relative);
    }

    const auto entry = name + "(basic)";
    writeFile(staged.path / rulesPath,
        "! layout = keycodes types compat symbols\n  " + name + " = " +
        entry + ' ' + entry + ' ' + entry + ' ' + entry + "\n" + rules +
        "\n! layout = symbols\n  " + name + " = +" + entry + "\n");
    writeFile(staged.path / xmlPath, insertLayout(xml, name, languages));
    validate(staged.path, root, map, name);

    for (const auto& path : {rulesPath, xmlPath})
        if (present(root / path))
            fs::permissions(staged.path / path, fs::status(root / path).permissions());

    auto next = files.begin();
    try {
        for (; next != files.end(); ++next) {
            fs::create_directories((root / *next).parent_path());
            fs::create_hard_link(staged.path / *next, root / *next);
        }
        fs::create_directories(root / rulesPath.parent_path());
        fs::rename(staged.path / rulesPath, root / rulesPath);
    } catch (...) {
        for (auto added = files.begin(); added != next; ++added) {
            std::error_code ec;
            fs::remove(root / *added, ec);
        }
        throw;
    }
    // Publish the discoverable entry only after all XKB components and rules exist.
    fs::rename(staged.path / xmlPath, root / xmlPath);
}
} // namespace td
