/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "android/editors.hpp"
#include "app_profile.hpp"
#include "custom_keymap.hpp"
#include "dictionary_editor.hpp"
#include "lexicon_editor.hpp"
#include "localized_option.hpp"
#include "policy/keymap.hpp"
#include "policy/runtime.hpp"
#include <fcitx-config/configuration.h>
#include <fcitx-config/enum.h>
#include <fcitx-config/option.h>
#include <fcitx-utils/key.h>
#include <string>
#include <vector>

namespace td::ui {
FCITX_CONFIG_ENUM_NAME(Language, "System", "En", "Vi")
}

namespace td::config {
using fcitx::EnumAnnotation;
using fcitx::Key;
using fcitx::KeyListConstrain;
enum class Mode {
    Preedit,
    Surrounding,
#if TD_WITH_EBPF
    Ebpf,
#endif
#if TD_WITH_UINPUT
    Uinput,
#endif
};
#if TD_WITH_EBPF && TD_WITH_UINPUT
FCITX_CONFIG_ENUM_NAME(Mode, "Preedit", "Surrounding", "eBPF", "uinput")
#elif TD_WITH_EBPF
FCITX_CONFIG_ENUM_NAME(Mode, "Preedit", "Surrounding", "eBPF")
#elif TD_WITH_UINPUT
FCITX_CONFIG_ENUM_NAME(Mode, "Preedit", "Surrounding", "uinput")
#else
FCITX_CONFIG_ENUM_NAME(Mode, "Preedit", "Surrounding")
#endif
#if TD_WITH_DIRECT
enum class Fallback { Passthrough, Preedit, Surrounding };
FCITX_CONFIG_ENUM_NAME(Fallback, "Passthrough", "Preedit", "Surrounding")
#endif
enum class OutputCodec {
    Unicode,
    Tcvn3,
    VniWindows,
    UnicodeNfd,
    Viqr,
    Viscii,
    Windows1258,
    Vps,
    Bkhcm1,
    Bkhcm2,
    VietwareFull,
    VietwareX,
    NcrDecimal,
    NcrHex,
    CUnicode,
    CUtf8Octal
};
FCITX_CONFIG_ENUM_NAME(OutputCodec, "Unicode", "TCVN3", "VNI Windows", "Unicode NFD", "VIQR",
                       "VISCII", "Windows 1258", "VPS", "BKHCM 1", "BKHCM 2", "Vietware Full",
                       "Vietware X", "NCR Decimal", "NCR Hex", "C Unicode Escape", "C UTF-8 Octal")
enum class Map : uint8_t {
    SimpleTelex,
    VNI,
    VIQR,
    TelexVni = td::mapTelexVni,
    TelexVniViqr = td::mapTelexVniViqr,
    Custom = td::mapCustom,
    Telex = td::mapTelex
};
FCITX_CONFIG_ENUM_NAME(Map, "Simple Telex", "VNI", "VIQR", "Telex + VNI", "Telex + VNI + VIQR",
                       "Custom", "Telex")
enum class Pending { Off, AfterOnset, Anywhere };
FCITX_CONFIG_ENUM_NAME(Pending, "Off", "AfterOnset", "Anywhere")
enum class Spell { Off, Relaxed, Strict };
FCITX_CONFIG_ENUM_NAME(Spell, "Off", "Relaxed", "Strict")
enum class Restore { Off, OnCommit, Immediate };
FCITX_CONFIG_ENUM_NAME(Restore, "Off", "OnCommit", "Immediate")
enum class SyllableHandling { Off, FreeMarking, AutoSegment };
FCITX_CONFIG_ENUM_NAME(SyllableHandling, "Off", "Free Marking", "Auto Segment")
#if TD_WITH_EBPF
enum class EbpfKeymap { Auto, Extended };
FCITX_CONFIG_ENUM_NAME(EbpfKeymap, "Auto", "Extended keycodes")
#endif

using ui::Language;
enum class IconStyle { Original, DrumMono, LetterV, Custom };
FCITX_CONFIG_ENUM_NAME(IconStyle, "Original", "Trống Đồng mono", "V mono", "Custom")

#if TD_ANDROID_CONFIG
#define TD_ICON_STYLE_OPTION
#else
#define TD_ICON_STYLE_OPTION                                                                       \
    OptionWithAnnotation<IconStyle, EnumAnnotation> icon{this, "IconStyle", "Icon style",          \
                                                         IconStyle::Original};                     \
    TooltipOption<std::string> customIcon{                                                         \
        this,                                                                                      \
        "CustomIcon",                                                                              \
        "Custom icon name",                                                                        \
        {},                                                                                        \
        {},                                                                                        \
        {},                                                                                        \
        fcitx::ToolTipAnnotation{                                                                  \
            "Used only with Custom. Enter an icon name without a path or extension, e.g. "         \
            "my-trongdong. "                                                                       \
            "Place my-trongdong.svg in ~/.local/share/icons/hicolor/scalable/status/ "             \
            "(or $XDG_DATA_HOME/icons/hicolor/scalable/status/). For Fcitx5 Flatpak, use "         \
            "~/.var/app/org.fcitx.Fcitx5/data/icons/hicolor/scalable/status/."}};
#endif
FCITX_CONFIGURATION(AppearanceSettings,
                    OptionWithAnnotation<Language, EnumAnnotation> language{
                        this, "Language", "Interface language", Language::System};
                    TD_ICON_STYLE_OPTION);
#undef TD_ICON_STYLE_OPTION

class InputMapOption : public OptionWithAnnotation<Map, EnumAnnotation> {
    using Base = OptionWithAnnotation<Map, EnumAnnotation>;

  public:
    using Base::Base;
    void dumpDescription(fcitx::RawConfig& config) const override {
        Base::dumpDescription(config);
#if !TD_ANDROID_CONFIG
        const auto index = std::to_string(static_cast<unsigned>(Map::Custom));
        config.setValueByPath("SubConfigPath/" + index, customKeymapUri);
#endif
    }
};

FCITX_CONFIGURATION(
    TypingSettings, InputMapOption map{this, "InputMethod", "Input map", Map::SimpleTelex};
    OptionWithAnnotation<Pending, EnumAnnotation> pending{this, "PendingTone", "Tone before vowel",
                                                          Pending::Off};
    OptionWithAnnotation<Spell, EnumAnnotation> spell{this, "Spelling", "Spelling check",
                                                      Spell::Relaxed};
    OptionWithAnnotation<Restore, EnumAnnotation> restore{this, "Restore", "Restore invalid input",
                                                          Restore::Immediate};
    Option<bool> modern{this, "ModernTone", "Place tone as in hoà, thuỷ", false};
    Option<bool> graphemeBackspace{this, "GraphemeBackspace",
                                   "Backspace deletes visible output instead of undoing a key",
                                   true};
    Option<bool> foreignOnset{this, "ForeignOnset", "Allow f/j/w/z as initial consonants", false};
    OptionWithAnnotation<SyllableHandling, EnumAnnotation> syllableHandling{
        this, "SyllableHandling", "Syllable handling", SyllableHandling::Off};);

#if TD_ANDROID_CONFIG
#define TD_APP_PROFILES_EDITOR
#else
#define TD_APP_PROFILES_EDITOR                                                                     \
    fcitx::SubConfigOption editAppProfiles{                                                        \
        this, "EditAppProfiles", ui::translate(ui::schemaLanguage(), "Edit app profiles…"),        \
        appProfileEditorUri};
#endif
#if TD_WITH_EBPF
inline constexpr auto defaultOutputMode = Mode::Ebpf;
#else
inline constexpr auto defaultOutputMode = Mode::Preedit;
#endif
#if TD_WITH_DIRECT
#define TD_FALLBACK_OPTION                                                                         \
    OptionWithAnnotation<Fallback, EnumAnnotation> fallback{                                       \
        this, "DefaultFallback", "Default fallback when the output backend is unavailable",        \
        Fallback::Preedit};
#else
#define TD_FALLBACK_OPTION
#endif
#if TD_WITH_UINPUT
#define TD_INPUT_LAYOUT_OPTION                                                                     \
    fcitx::SubConfigOption assignLayout{                                                           \
        this, "AssignInputLayout",                                                                 \
        ui::translate(ui::schemaLanguage(), "Assign a Fcitx layout to Trống Đồng…"),               \
        "fcitx://config/addon/trongdong/input-layout"};
#else
#define TD_INPUT_LAYOUT_OPTION
#endif
FCITX_CONFIGURATION(
    OutputSettings,
    OptionWithAnnotation<Mode, EnumAnnotation> mode{this, "Mode", "Output mode", defaultOutputMode};
    OptionWithAnnotation<OutputCodec, EnumAnnotation> codec{
        this, "OutputCodec", "Default output encoding", OutputCodec::Unicode};
    TD_FALLBACK_OPTION TD_INPUT_LAYOUT_OPTION TD_APP_PROFILES_EDITOR);
#undef TD_INPUT_LAYOUT_OPTION
#undef TD_FALLBACK_OPTION
#undef TD_APP_PROFILES_EDITOR

FCITX_CONFIGURATION(
    ShortcutsSettings,
    KeyListOption cycleModeKey{
        this, "CycleModeKey", "Cycle output mode", {Key("Control+grave")}, KeyListConstrain()};
    KeyListOption restoreKey{this,
                             "RestoreKey",
                             "Restore original keystrokes",
                             {Key("Escape")},
                             KeyListConstrain(fcitx::KeyConstrainFlag::AllowModifierLess)};
    KeyListOption preeditKey{this, "PreeditKey", "Select Preedit mode", {}, KeyListConstrain()};
    KeyListOption surroundingKey{
        this, "SurroundingKey", "Select Surrounding mode", {}, KeyListConstrain()};
    KeyListOption macroKey{this, "MacroKey", "Expand the current macro", {}, KeyListConstrain()};
    KeyListOption suggestion1Key{
        this, "Suggestion1Key", "Select suggestion 1", {Key("Alt+1")}, KeyListConstrain()};
    KeyListOption suggestion2Key{
        this, "Suggestion2Key", "Select suggestion 2", {Key("Alt+2")}, KeyListConstrain()};
    KeyListOption suggestion3Key{
        this, "Suggestion3Key", "Select suggestion 3", {Key("Alt+3")}, KeyListConstrain()};);

#if TD_ANDROID_CONFIG
#define TD_DICTIONARY_PATH_FIELDS                                                                  \
    fcitx::HiddenOption<std::string> dictionaryPath{this, "DictionaryPath", "", ""};
#define TD_DICTIONARY_BUTTON
#define TD_LEXICON_DESKTOP_FIELDS                                                                  \
    fcitx::HiddenOption<std::string> importPath{this, "ImportPath", "", ""};                       \
    fcitx::HiddenOption<std::string> exportPath{this, "ExportPath", "", ""};
#else
#if TD_WITH_DICTIONARY_GUI
#define TD_DICTIONARY_EDITOR_OPTION fcitx::ExternalOption
#else
#define TD_DICTIONARY_EDITOR_OPTION fcitx::SubConfigOption
#endif
#define TD_DICTIONARY_PATH_FIELDS                                                                  \
    TooltipOption<std::string> dictionaryPath{                                                     \
        this,                                                                                      \
        "DictionaryPath",                                                                          \
        "Dictionary path",                                                                         \
        "",                                                                                        \
        {},                                                                                        \
        {},                                                                                        \
        fcitx::ToolTipAnnotation{                                                                  \
            "Use an absolute path. Leave empty to use the installed dictionary."}};
#define TD_DICTIONARY_BUTTON                                                                       \
    TD_DICTIONARY_EDITOR_OPTION editDictionary{                                                    \
        this, "EditDictionary", ui::translate(ui::schemaLanguage(), "Edit dictionary…"),           \
        TD_WITH_DICTIONARY_GUI ? dictionaryGuiUri : dictionaryEditorUri};
#define TD_LEXICON_DESKTOP_FIELDS                                                                  \
    fcitx::SubConfigOption editLexicon{                                                            \
        this, "EditLexicon", ui::translate(ui::schemaLanguage(), "Edit macros and word rules…"),   \
        lexiconEditorUri};                                                                         \
    Option<std::string> importPath{this, "ImportPath", "Explicit path to import auxiliary data",   \
                                   ""};                                                            \
    Option<std::string> exportPath{this, "ExportPath", "Explicit path to export auxiliary data",   \
                                   ""};
#endif
FCITX_CONFIGURATION(
    LexiconSettings, Option<bool> commonDictionary{this, "CommonDictionary",
                                                   "Use Vietnamese word dictionary", false};
    TD_DICTIONARY_PATH_FIELDS fcitx::HiddenOption<std::string> editedDictionaryFor{
        this, "EditedDictionaryFor", "", ""};
    fcitx::HiddenOption<std::string> editedDictionaryWords{this, "EditedDictionaryWords", "", ""};
    TD_DICTIONARY_BUTTON Option<bool> macrosAuto{this, "MacrosAuto",
                                                 "Expand macros at a word boundary", true};
    Option<bool> suggestions{this, "Suggestions", "Show dictionary suggestions", false};
    fcitx::HiddenOption<std::vector<std::string>> lexicon{this, "Lexicon", "", {}};
    TD_LEXICON_DESKTOP_FIELDS);
#undef TD_DICTIONARY_EDITOR_OPTION
#undef TD_DICTIONARY_PATH_FIELDS
#undef TD_DICTIONARY_BUTTON
#undef TD_LEXICON_DESKTOP_FIELDS

#if TD_WITH_EBPF
FCITX_CONFIGURATION(EbpfSettings,
                    KeyListOption ebpfKey{
                        this, "EbpfKey", "Select eBPF preference", {}, KeyListConstrain()};
                    OptionWithAnnotation<EbpfKeymap, EnumAnnotation> ebpfKeymap{
                        this, "EbpfKeymap", "eBPF Wayland keymap", EbpfKeymap::Auto};);
#define TD_OPTIONAL_GROUP Option<EbpfSettings> ebpf{this, "Ebpf", "eBPF"};
#else
#define TD_OPTIONAL_GROUP
#endif

#if TD_ANDROID_CONFIG
#define TD_SHORTCUTS fcitx::HiddenOption<ShortcutsSettings> shortcuts{this, "Shortcuts", "", {}};
#define TD_PLATFORM_OPTIONS                                                                        \
    fcitx::HiddenOption<AppearanceSettings> appearance{this, "Appearance", "", {}};                \
    Option<AndroidEditors> androidEditors{this, "AndroidEditors", "Dictionaries and profiles"};
#else
#define TD_SHORTCUTS Option<ShortcutsSettings> shortcuts{this, "Shortcuts", "Shortcuts"};
#define TD_PLATFORM_OPTIONS Option<AppearanceSettings> appearance{this, "Appearance", "Appearance"};
#endif

FCITX_CONFIGURATION(
    Settings, Option<TypingSettings> typing{this, "Typing", "Typing"};
    Option<OutputSettings> output{this, "Output", "Output"};
    TD_SHORTCUTS Option<LexiconSettings> lexicon{this, "Lexicon", "Dictionary and macros"};
    TD_OPTIONAL_GROUP TD_PLATFORM_OPTIONS
#if TD_ANDROID_CONFIG
        Option<CustomKeymapSettings>
            customKeymap{this, "CustomKeymap", "Custom input map"};
#else
        fcitx::HiddenOption<CustomKeymapSettings>
            customKeymap{this, "CustomKeymap", "", {}};
#endif
    fcitx::HiddenOption<std::vector<AppProfile>> appProfiles{this, "AppProfiles", "", {}};);
#undef TD_OPTIONAL_GROUP
#undef TD_PLATFORM_OPTIONS
#undef TD_SHORTCUTS
inline constexpr auto configPath = "conf/trongdong.conf";

bool applySettings(Settings&, TdEngine*, const fcitx::RawConfig&, bool allowIO);
std::string dictionarySourceId(const LexiconSettings&);
std::string dictionarySourcePath(const LexiconSettings&);
bool usesEditedDictionary(const LexiconSettings&);
std::string lexiconConfigText(const std::vector<std::string>&);
std::vector<std::string> optionRows(const std::string&);

} // namespace td::config
