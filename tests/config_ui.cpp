/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "config/app_profiles.hpp"
#include "config/settings.hpp"
#include <fcitx-config/iniparser.h>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string_view>

#define CHECK(x)                                                                                  \
    do {                                                                                          \
        if (!(x)) {                                                                               \
            std::cerr << "Config check failed at line " << __LINE__ << ": " << #x << '\n';           \
            std::abort();                                                                         \
        }                                                                                         \
    } while (false)

using fcitx::RawConfig;
using td::config::KeymapLayout;
using td::config::Settings;

static bool valueIs(const RawConfig& config, const std::string& path, std::string_view expected) {
    const auto* value = config.valueByPath(path);
    return value && *value == expected;
}

int main() {
    Settings settings;
    CHECK(*settings.ebpf->keymapLayout == KeymapLayout::Separate);
    RawConfig description;
    settings.dumpDescription(description);
    CHECK(valueIs(description, "Settings/Ebpf/Type", "Ebpf$EbpfSettings"));
    CHECK(!description.get("Settings/AppProfiles"));
    const std::string editor = "Lexicon$LexiconSettings/EditDictionary/";
    CHECK(valueIs(description, editor + "External",
                  TD_WITH_DICTIONARY_GUI ? td::config::dictionaryGuiUri
                                         : td::config::dictionaryEditorUri));
#if !TD_WITH_DICTIONARY_GUI
    CHECK(valueIs(description, editor + "LaunchSubConfig", "True"));
#endif
    RawConfig profilesSchema;
    td::config::AppProfilesSettings().dumpDescription(profilesSchema);
    CHECK(valueIs(profilesSchema, "AppProfiles$AppProfile/Ebpf/Type", "AppProfiles$Ebpf$EbpfProfile"));
    CHECK(valueIs(profilesSchema, "AppProfiles$AppProfile/Typing/Type", "AppProfiles$Typing$AppTypingProfile"));
    CHECK(valueIs(profilesSchema, "AppProfiles$Typing$AppTypingProfile/Restore/Enum/0", "Default"));
    CHECK(valueIs(description, "Ebpf$EbpfSettings/KeymapLayout/Enum/0", "Separate"));
    CHECK(valueIs(description, "Ebpf$EbpfSettings/KeymapLayout/Enum/1", "Hybrid"));
    const auto* tooltip = description.valueByPath("Ebpf$EbpfSettings/KeymapLayout/Tooltip");
    CHECK(tooltip && tooltip->find("Restart the app") != tooltip->npos &&
          tooltip->find("no app restart") != tooltip->npos &&
          tooltip->find("stay rebound") != tooltip->npos);

    {
        const td::ui::SchemaLanguageScope scope(td::ui::Language::Vi);
        Settings vietnamese;
        RawConfig schema;
        vietnamese.dumpDescription(schema);
        CHECK(valueIs(schema, "Ebpf$EbpfSettings/KeymapLayout/Enum/0", "Separate"));
        CHECK(valueIs(schema, "Ebpf$EbpfSettings/KeymapLayout/EnumI18n/0", "Tách riêng"));
        RawConfig viProfiles;
        td::config::AppProfilesSettings().dumpDescription(viProfiles);
        CHECK(valueIs(viProfiles, "AppProfiles$Ebpf$EbpfProfile/Erase/EnumI18n/2", "Cả cụm chữ"));
        RawConfig dedicated;
        td::config::DedicatedKeysSettings().dumpDescription(dedicated);
        CHECK(valueIs(dedicated, "Entries$DedicatedKeyRow/Key/EnumI18n/13", "Tắt tiếng"));
        const auto* viTooltip = schema.valueByPath("Ebpf$EbpfSettings/KeymapLayout/Tooltip");
        CHECK(viTooltip && viTooltip->starts_with("Tách riêng:"));
    }

    const std::vector<std::string> keys{"FK01", "MUTE", "OTHER"};
    CHECK(td::config::dedicatedKeyNames(td::config::dedicatedKeyRows(keys)) == keys);

    const auto newEngine = [] {
        return std::unique_ptr<TdEngine, decltype(&td_engine_free)>(td_engine_new(), td_engine_free);
    };
    auto engine = newEngine();
    RawConfig change;
    change.setValueByPath("Ebpf/KeymapLayout", "Hybrid");
    change.setValueByPath("Typing/InputMethod", "VNI");
    change.setValueByPath("AppProfiles/0/AppId", "fixture");
    change.setValueByPath("AppProfiles/0/Ebpf/Fallback", "Surrounding");
    change.setValueByPath("AppProfiles/0/Typing/MacrosAuto", "Off");
    change.setValueByPath("AppProfiles/0/Typing/Suggestions", "On");
    change.setValueByPath("AppProfiles/0/Typing/Restore", "OnCommit");
    CHECK(td::config::applySettings(settings, engine.get(), change, true));
    CHECK(*settings.ebpf->keymapLayout == KeymapLayout::Hybrid);
    CHECK(td::config::saveSettings(settings, td::appProfiles(*engine)));

    RawConfig ini;
    fcitx::readAsIni(ini, td::config::configPath);
    CHECK(valueIs(ini, "Ebpf/KeymapLayout", "Hybrid"));
    CHECK(!ini.get("AppProfiles"));
    CHECK(td::config::restoreProfiles(ini));
    Settings restored;
    auto restoredEngine = newEngine();
    CHECK(td::config::applySettings(restored, restoredEngine.get(), ini, false));

    RawConfig current;
    restored.save(current);
    CHECK(valueIs(current, "Ebpf/KeymapLayout", "Hybrid"));
    CHECK(valueIs(current, "Typing/InputMethod", "VNI"));
    CHECK(valueIs(current, "AppProfiles/0/Ebpf/Fallback", "Surrounding"));
    CHECK(valueIs(current, "AppProfiles/0/Typing/MacrosAuto", "Off"));
    CHECK(valueIs(current, "AppProfiles/0/Typing/Suggestions", "On"));
    CHECK(valueIs(current, "AppProfiles/0/Typing/Restore", "OnCommit"));

    RawConfig partial;
    partial.setValueByPath("Ebpf/KeymapLayout", "Separate");
    CHECK(td::config::applySettings(restored, restoredEngine.get(), partial, true));
    CHECK(*restored.ebpf->keymapLayout == KeymapLayout::Separate);
    CHECK(td::config::saveSettings(restored, td::appProfiles(*restoredEngine)));
    RawConfig saved;
    fcitx::readAsIni(saved, td::config::configPath);
    CHECK(*restored.typing->map == td::config::Map::VNI);
    Settings defaults;
    defaults.load(saved, true);
    CHECK(*defaults.ebpf->keymapLayout == KeymapLayout::Separate);
    CHECK(*defaults.typing->map == td::config::Map::VNI);
}
