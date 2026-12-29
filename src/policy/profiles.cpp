/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "profiles.hpp"
#include "codec.hpp"
#include "text.hpp"
#include <algorithm>
#include <span>
#include <stdexcept>
#include <utility>

namespace td {
namespace {
#if TD_WITH_EBPF
constexpr std::string_view header = "app_id,mode,encoding,fallback,keymap,erase";
constexpr std::string_view previousHeader = "app_id,mode,encoding,fallback,keymap";
constexpr std::string_view fallbackHeader = "app_id,mode,encoding,fallback";
enum ProfileColumn { AppId, Mode, Encoding, Fallback, Keymap, Erase, Suggestions, MacrosAuto, Restore, AllowPrivateInput, ColumnCount };
constexpr std::array<string_view, ColumnCount> columnNames{
    "app_id", "mode", "encoding", "fallback", "keymap", "erase", "suggestions", "macros_auto", "restore", "allow_private_input"};
#elif TD_WITH_UINPUT
constexpr std::string_view fallbackHeader = "app_id,mode,encoding,fallback";
enum ProfileColumn { AppId, Mode, Encoding, Fallback, Suggestions, MacrosAuto, Restore, AllowPrivateInput, ColumnCount };
constexpr std::array<string_view, ColumnCount> columnNames{"app_id", "mode", "encoding", "fallback", "suggestions", "macros_auto", "restore", "allow_private_input"};
#else
constexpr std::string_view header = "app_id,mode,encoding";
enum ProfileColumn { AppId, Mode, Encoding, Suggestions, MacrosAuto, Restore, AllowPrivateInput, ColumnCount };
constexpr std::array<string_view, ColumnCount> columnNames{"app_id", "mode", "encoding", "suggestions", "macros_auto", "restore", "allow_private_input"};
#endif

bool validAppId(string_view name) {
    return !name.empty() && name.size() <= 1024 && utf8Valid(name) && !anyScalar(name, control);
}

std::optional<uint8_t> choice(string_view value, std::span<const string_view> names) {
    if (value.empty())
        return {};
    const auto it = std::ranges::find(names, value);
    if (it == names.end()) {
#if TD_WITH_EBPF
        throw std::invalid_argument("Unknown app profile choice");
#else
        return {};
#endif
    }
    return static_cast<uint8_t>(it - names.begin());
}

std::string csvField(string_view& row) {
    if (!row.starts_with('"')) {
        const auto end = row.find(',');
        const auto field = row.substr(0, end);
        if (field.find('"') != field.npos)
            throw std::invalid_argument("Quote in an unquoted app profile field");
        row.remove_prefix(field.size());
        return std::string(field);
    }
    row.remove_prefix(1);
    std::string result;
    while (!row.empty()) {
        const auto ch = row.front();
        row.remove_prefix(1);
        if (ch != '"') {
            result += ch;
        } else if (row.starts_with('"')) {
            row.remove_prefix(1);
            result += '"';
        } else {
            return result;
        }
    }
    throw std::invalid_argument("Unclosed quoted app profile field");
}

template <typename Visitor>
size_t visitCsvRow(string_view row, Visitor visit) {
    for (size_t i = 0;; ++i) {
        visit(i, csvField(row));
        if (row.empty())
            return i + 1;
        if (!row.starts_with(','))
            throw std::invalid_argument("Expected comma after app profile field");
        row.remove_prefix(1);
    }
}

struct ProfileColumns {
    static constexpr size_t missing = string_view::npos;
    std::array<size_t, ColumnCount> positions;
    size_t width;

    explicit ProfileColumns(string_view row) {
        positions.fill(missing);
        width = visitCsvRow(row, [&](size_t index, const std::string& name) {
            const auto it = std::ranges::find(columnNames, trim(name));
            if (it == columnNames.end())
                return;
            auto& position = positions[it - columnNames.begin()];
            if (position != missing)
                throw std::invalid_argument("Duplicate app profile column: " + name);
            position = index;
        });
        if (positions[AppId] == missing)
            throw std::invalid_argument("App profiles CSV requires an app_id column");
    }

    std::array<std::string, ColumnCount> read(string_view row) const {
        std::array<std::string, ColumnCount> fields;
        visitCsvRow(row, [&](size_t index, std::string value) {
            if (index >= width)
                throw std::invalid_argument("App profile row has fields without headers");
            const auto it = std::ranges::find(positions, index);
            if (it != positions.end())
                fields[it - positions.begin()] = std::move(value);
        });
        return fields;
    }
};

void writeField(std::string& out, string_view value) {
    if (value.find_first_of(",\"") == value.npos) {
        out += value;
        return;
    }
    out += '"';
    for (auto ch : value) {
        out += ch;
        if (ch == '"')
            out += '"';
    }
    out += '"';
}
} // namespace

AppProfiles readAppProfiles(string_view input) {
    AppProfiles profiles;
    if (input.empty())
        return profiles;
    if (input.starts_with("\xef\xbb\xbf"))
        input.remove_prefix(3);
    const ProfileColumns columns(trim(cut(input, '\n')));
    while (!input.empty()) {
        auto row = cut(input, '\n');
        if (row.ends_with('\r'))
            row.remove_suffix(1);
        if (row.empty())
            continue;
        auto fields = columns.read(row);
        auto& name = fields[AppId];
        AppPreference profile;
        profile.mode = choice(fields[Mode], modes);
        profile.encoding = choice(fields[Encoding], codecNames);
#if TD_WITH_DIRECT
        profile.fallback = choice(fields[Fallback], fallbacks);
#endif
#if TD_WITH_EBPF
        profile.keymap = choice(fields[Keymap], keymaps);
        profile.erase = choice(fields[Erase], eraseUnits);
#endif
        profile.suggestions = choice(fields[Suggestions], profileToggles);
        profile.macrosAuto = choice(fields[MacrosAuto], profileToggles);
        profile.restore = choice(fields[Restore], restoreModes);
        profile.allowPrivateInput = choice(fields[AllowPrivateInput], profileToggles);
        if (!validAppId(name) || !profiles.try_emplace(std::move(name), profile).second)
            throw std::invalid_argument("Invalid or duplicate app ID in profiles");
    }
    std::erase_if(profiles, [](const auto& row) { return row.second.empty(); });
    return profiles;
}

std::string writeAppProfiles(const AppProfiles& profiles) {
#if TD_WITH_EBPF
    const bool hasKeymap = std::ranges::any_of(profiles, [](const auto& row) {
        return row.second.keymap.has_value();
    });
    const bool hasErase = std::ranges::any_of(profiles, [](const auto& row) {
        return row.second.erase.has_value();
    });
    std::string result(hasErase ? header : hasKeymap ? previousHeader : fallbackHeader);
#elif TD_WITH_UINPUT
    std::string result(fallbackHeader);
#else
    std::string result(header);
#endif
    const bool hasTyping = std::ranges::any_of(profiles, [](const auto& row) {
        return row.second.suggestions || row.second.macrosAuto || row.second.restore;
    });
    if (hasTyping)
        result += ",suggestions,macros_auto,restore";
    const bool hasPrivate = std::ranges::any_of(profiles, [](const auto& row) {
        return row.second.allowPrivateInput.has_value();
    });
    if (hasPrivate)
        result += ",allow_private_input";
    result += '\n';
    for (const auto& [name, selection] : profiles) {
        if (!validAppId(name) || (selection.mode && *selection.mode >= modes.size()) ||
            (selection.suggestions && *selection.suggestions >= profileToggles.size()) ||
            (selection.macrosAuto && *selection.macrosAuto >= profileToggles.size()) ||
            (selection.restore && *selection.restore >= restoreModes.size()) ||
            (selection.allowPrivateInput && *selection.allowPrivateInput >= profileToggles.size()) ||
#if TD_WITH_DIRECT
            (selection.fallback && *selection.fallback >= fallbacks.size()) ||
#endif
#if TD_WITH_EBPF
            (selection.keymap && *selection.keymap >= keymaps.size()) ||
            (selection.erase && *selection.erase >= eraseUnits.size()) ||
#endif
            (selection.encoding && *selection.encoding >= codecNames.size()))
            throw std::invalid_argument("Invalid app profile");
        if (selection.empty())
            continue;
        writeField(result, name);
        result += ',';
        if (selection.mode)
            writeField(result, modes[*selection.mode]);
        result += ',';
        if (selection.encoding)
            writeField(result, codecNames[*selection.encoding]);
#if TD_WITH_DIRECT
        result += ',';
        if (selection.fallback)
            writeField(result, fallbacks[*selection.fallback]);
#endif
#if TD_WITH_EBPF
        if (hasKeymap || hasErase) {
            result += ',';
            if (selection.keymap)
                writeField(result, keymaps[*selection.keymap]);
        }
        if (hasErase) {
            result += ',';
            if (selection.erase)
                writeField(result, eraseUnits[*selection.erase]);
        }
#endif
        if (hasTyping) {
            const auto appendChoice = [&](std::optional<uint8_t> value, const auto& names) {
                result += ',';
                if (value)
                    writeField(result, names[*value]);
            };
            appendChoice(selection.suggestions, profileToggles);
            appendChoice(selection.macrosAuto, profileToggles);
            appendChoice(selection.restore, restoreModes);
        }
        if (hasPrivate) {
            result += ',';
            if (selection.allowPrivateInput)
                writeField(result, profileToggles[*selection.allowPrivateInput]);
        }
        result += '\n';
    }
    return result;
}

void updateAppProfile(AppProfiles& profiles, string_view name, bool encoding,
                      std::optional<uint8_t> value) {
    auto position = profiles.find(name);
    if (position == profiles.end()) {
        if (!value)
            return;
        position = profiles.try_emplace(std::string(name)).first;
    }
    auto& prefs = position->second;
    (encoding ? prefs.encoding : prefs.mode) = value;
    if (prefs.empty())
        profiles.erase(position);
}

} // namespace td
