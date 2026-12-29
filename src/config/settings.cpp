/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "settings.hpp"
#include "app_profiles.hpp"
#include "fcitx/log.hpp"
#if __has_include(<fcitx-utils/standardpaths.h>)
#include <fcitx-utils/standardpaths.h>
#else
#include <fcitx-utils/standardpath.h>
#endif
#include <sstream>
#include <string_view>
#include <utility>

namespace td::config {
using namespace fcitx;
namespace {
std::string defaultDictionaryPath() {
#if __has_include(<fcitx-utils/standardpaths.h>)
    const auto path =
        StandardPaths::global().locate(StandardPathsType::Data, "trongdong/vi-common.txt");
    return path.string();
#else
    return StandardPath::global().locate(StandardPath::Type::Data, "trongdong/vi-common.txt");
#endif
}
TdBytes bytes(std::string_view s) { return {s.data(), s.size()}; }
std::string copy(TdBytes s) { return s.len ? std::string(s.data, s.len) : std::string{}; }
} // namespace

std::string dictionarySourceId(const LexiconSettings& settings) {
    return settings.dictionaryPath->empty() ? "bundled" : *settings.dictionaryPath;
}
std::string dictionarySourcePath(const LexiconSettings& settings) {
    return settings.dictionaryPath->empty() ? defaultDictionaryPath() : *settings.dictionaryPath;
}
bool usesEditedDictionary(const LexiconSettings& settings) {
    return *settings.editedDictionaryFor == dictionarySourceId(settings);
}

std::string lexiconConfigText(const std::vector<std::string>& lines) {
    std::string out;
    for (auto line : lines) {
        if (line.find('\t') == std::string::npos) {
            auto first = line.find("\\t");
            if (first != std::string::npos) {
                const auto kind = line.substr(0, first);
                line.replace(first, 2, 1, '\t');
                if (kind == "macro" || kind == "explicit") {
                    const auto second = line.find("\\t", first + 1);
                    if (second != std::string::npos) {
                        line.replace(second, 2, 1, '\t');
                    }
                }
            }
        }
        out += line;
        out += '\n';
    }
    return out;
}
std::vector<std::string> optionRows(const std::string& text) {
    std::vector<std::string> result;
    std::istringstream in(text);
    for (std::string row; std::getline(in, row);) {
        if (!row.empty() && !row.starts_with('#'))
            result.push_back(std::move(row));
    }
    return result;
}
bool applySettings(Settings& settings, TdEngine* engine, const RawConfig& rawConfig, bool allowIO) {
    Settings next = settings;
    auto config = rawConfig;
    if (const auto* value = config.valueByPath("Output/Mode")) {
        if (*value == "Classic") {
            config.setValueByPath("Output/Mode", "Preedit");
#if TD_WITH_EBPF
        } else if (*value == "Auto" || *value == "Ebpf") {
            config.setValueByPath("Output/Mode", "eBPF");
#endif
        }
        if (std::ranges::find(td::modes, *config.valueByPath("Output/Mode")) == td::modes.end())
            config.setValueByPath("Output/Mode", "Preedit");
    }
#if TD_WITH_DIRECT
    if (!config.valueByPath("Output/DefaultFallback"))
        if (const auto* oldFallback = config.valueByPath("Ebpf/DefaultFallback"))
            config.setValueByPath("Output/DefaultFallback", *oldFallback);
#endif
    next.load(config, true);
#if TD_ANDROID_CONFIG
    next.appearance.mutableValue()->language.setValue(ui::Language::System);
    next.lexicon.mutableValue()->dictionaryPath.setValue(std::string{});
    if (*next.typing->map == Map::Custom && next.customKeymap->bindings->empty())
        next.typing.mutableValue()->map.setValue(Map::SimpleTelex);
#endif
    const auto lex = lexiconConfigText(*next.lexicon->lexicon);
    std::string profiles, custom;
    try {
        custom = packCustomBindings(*next.customKeymap->bindings);
    } catch (const std::exception& e) {
        TD_WARN("config: settings rejected: " << e.what());
        return false;
    }
    try {
        profiles = writeAppProfiles(profilesFromConfig(config, appProfiles(*engine)));
    } catch (const std::exception& e) {
        TD_WARN("config: app profiles rejected: " << e.what());
        return false;
    }
    TdConfig c{};
    c.mode = static_cast<uint8_t>(*next.output->mode);
    c.allow_private_input = *next.output->allowPrivateInput;
    c.map = static_cast<uint8_t>(*next.typing->map);
    c.pending = static_cast<uint8_t>(*next.typing->pending);
    c.spell = static_cast<uint8_t>(*next.typing->spell);
    c.restore = static_cast<uint8_t>(*next.typing->restore);
    c.modern = *next.typing->modern;
    c.grapheme = *next.typing->graphemeBackspace;
    c.macros_auto = *next.lexicon->macrosAuto;
    c.suggestions = *next.lexicon->suggestions;
    const auto syllables = *next.typing->syllableHandling;
    c.free_marking = syllables == SyllableHandling::FreeMarking;
    c.auto_segment = syllables == SyllableHandling::AutoSegment;
    c.common_dictionary = *next.lexicon->commonDictionary;
    const auto dictionaryPath = c.common_dictionary ? dictionarySourcePath(*next.lexicon)
                                                    : std::string{};
    c.dictionary_path = bytes(dictionaryPath);
    if (c.common_dictionary && usesEditedDictionary(*next.lexicon))
        c.dictionary_override = bytes(*next.lexicon->editedDictionaryWords);
    c.foreign_onset = *next.typing->foreignOnset;
    c.custom = bytes(custom);
    c.lexicon = bytes(lex);
    c.app_profiles = bytes(profiles);
    c.codec = static_cast<uint8_t>(*next.output->codec);
#if TD_WITH_DIRECT
    c.fallback = static_cast<uint8_t>(*next.output->fallback);
#endif
    if (allowIO) {
        c.import_path = bytes(*next.lexicon->importPath);
        c.export_path = bytes(*next.lexicon->exportPath);
    }
    if (!td_engine_configure(engine, &c)) {
        TD_WARN("config: settings rejected: " << copy(td_engine_error(engine)));
        return false;
    }
    if (c.import_path.len) {
        next.lexicon.mutableValue()->lexicon.setValue(optionRows(copy(td_engine_lexicon(engine))));
    }
    next.appProfiles.setValue(profileRows(appProfiles(*engine)));
    settings = next;
    settings.lexicon.mutableValue()->importPath.setValue(std::string{});
    settings.lexicon.mutableValue()->exportPath.setValue(std::string{});
    return true;
}

} // namespace td::config
