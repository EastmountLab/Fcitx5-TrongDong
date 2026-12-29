/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "addon.hpp"
#include "config/app_profiles.hpp"
#include "log.hpp"
#include "policy/text.hpp"
#include "policy/word_file.hpp"
#if TD_WITH_UINPUT
#include <fcitx/inputmethodmanager.h>
#endif
#include <algorithm>
#include <charconv>
#include <optional>

namespace td::frontend {
using namespace config;
using fcitx::Configuration;
using fcitx::RawConfig;

namespace {
#if TD_WITH_UINPUT
FCITX_CONFIGURATION(InputLayoutSettings,
    fcitx::Option<std::string> layout{
        this, "Layout", "Fcitx layout override for Trống Đồng (empty uses the group layout)", {}};);
#endif
std::vector<std::string> wordsForEditor(const LexiconSettings& settings, const TdEngine& engine) {
    if (*settings.commonDictionary)
        return dictionaryWords(td::dictionaryEntries(engine));
    auto text = usesEditedDictionary(settings)
                    ? *settings.editedDictionaryWords
                    : td::readWordFile(dictionarySourcePath(settings), "Dictionary");
    const td::Dictionary dict(std::move(text));
    return dictionaryWords({dict.index.entries, dict.index.count});
}
std::optional<std::vector<std::string>> dictionaryChange(
    RawConfig& change, const LexiconSettings& settings,
    const std::vector<std::string>& original, const std::vector<std::string>& proposed) {
    const td::Dictionary validated(packDictionaryWords(proposed));
    auto words = dictionaryWords({validated.index.entries, validated.index.count});
    if (words == original)
        return std::nullopt;
    change.setValueByPath("Lexicon/EditedDictionaryFor", dictionarySourceId(settings));
    change.setValueByPath("Lexicon/EditedDictionaryWords", packDictionaryWords(words));
    return words;
}

std::optional<std::size_t> dictionaryPageOffset(std::string_view path, std::string_view prefix,
                                                std::size_t words) {
    if (prefix.empty() || !path.starts_with(prefix))
        return std::nullopt;
    path.remove_prefix(prefix.size());
    std::size_t page = 0;
    const auto end = path.data() + path.size();
    const auto parsed = std::from_chars(path.data(), end, page);
    if (parsed.ec != std::errc{} || parsed.ptr != end || page == 0 ||
        page - 1 > (words == 0 ? 0 : (words - 1) / dictionaryPageSize))
        return std::nullopt;
    return (page - 1) * dictionaryPageSize;
}
} // namespace

#if TD_ANDROID_CONFIG
void Addon::populateAndroidEditors(Settings& display) const {
    auto* editors = display.androidEditors.mutableValue();
    editors->profiles.setValue(profileRows(appProfiles(*engine_)));
    editors->rules.setValue(lexiconEditorRows(lexiconConfigText(*settings_.lexicon->lexicon)));
    try {
        editors->words.setValue(wordsForEditor(*settings_.lexicon, *engine_));
    } catch (const std::exception& error) {
        TD_WARN("config: could not display dictionary words: " << error.what());
    }
}

bool Addon::loadAndroidEditors(RawConfig& raw) const {
    const auto section = raw.get("AndroidEditors");
    if (!section)
        return true;
    try {
        if (const auto submitted = section->get("Profiles")) {
            RawConfig rows;
            auto profilesNode = rows.get("AppProfiles", true);
            submitted->visitSubItems([&](const RawConfig& row, const std::string& index) {
                const auto* id = row.valueByPath("AppId");
                if (!id || td::trim(*id).empty())
                    throw std::invalid_argument("Missing Android app ID");
                *profilesNode->get(index, true) = row;
                return true;
            });
            const auto profiles = profilesFromConfig(rows, {});
            if (profiles != appProfiles(*engine_))
                fcitx::marshallOption(*raw.get("AppProfiles", true), profileRows(profiles));
        }
        if (const auto submitted = section->get("Rules")) {
            const auto rules = androidLexiconOptionRows(*submitted);
            if (rules != lexiconOptionRows(lexiconEditorRows(lexiconConfigText(*settings_.lexicon->lexicon))))
                fcitx::marshallOption(*raw.get("Lexicon/Lexicon", true), rules);
        }
        if (const auto submitted = section->get("Words")) {
            std::vector<std::string> words;
            if (!fcitx::unmarshallOption(words, *submitted, false))
                throw std::invalid_argument("Invalid Android dictionary");
            const auto original = wordsForEditor(*settings_.lexicon, *engine_);
            if (words != original)
                dictionaryChange(raw, *settings_.lexicon, original, words);
        }
    } catch (const std::exception& error) {
        TD_WARN("config: Android editor settings rejected: " << error.what());
        return false;
    }
    raw.remove("AndroidEditors");
    return true;
}
#endif

const Configuration* Addon::getSubConfig(const std::string& path) const {
    const ui::SchemaLanguageScope scope(ui::resolve(*settings_.appearance->language));
#if TD_WITH_UINPUT
    if (path == "input-layout") {
        auto dialog = std::make_unique<InputLayoutSettings>();
        dialog->layout.setValue(instance_->inputMethodManager().currentGroup().layoutFor("trongdong"));
        displayDialog_ = std::move(dialog);
        return displayDialog_.get();
    }
#endif
    if (path == customKeymapPath) {
#if TD_ANDROID_CONFIG
        return nullptr;
#else
        displayDialog_ = std::make_unique<CustomKeymapSettings>(*settings_.customKeymap);
#endif
    } else if (path == appProfileEditorPath) {
        auto dialog = std::make_unique<AppProfilesSettings>();
        dialog->appProfiles.setValue(profileRows(td::appProfiles(*engine_)));
        displayDialog_ = std::move(dialog);
    } else if (path == lexiconEditorPath) {
        auto dialog = std::make_unique<LexiconEditorSettings>();
        dialog->entries.setValue(lexiconEditorRows(lexiconConfigText(*settings_.lexicon->lexicon)));
        displayDialog_ = std::move(dialog);
    } else if (path == dictionaryModelPath) {
        auto model = std::make_unique<DictionaryModelSettings>();
        try {
            model->text.setValue(packDictionaryWords(wordsForEditor(*settings_.lexicon, *engine_)));
        } catch (const std::exception& error) {
            TD_WARN("config: could not open dictionary editor: " << error.what());
            return nullptr;
        }
        model->source.setValue(dictionarySourceId(*settings_.lexicon));
        model->language.setValue(ui::schemaLanguage() == ui::Language::Vi ? "Vi" : "En");
        model->edited.setValue(usesEditedDictionary(*settings_.lexicon));
        displayDialog_ = std::move(model);
    } else if (path == dictionaryAddPath) {
        displayDialog_ = std::make_unique<DictionaryAddSettings>();
    } else if (path == dictionaryEditorPath) {
        auto dialog = std::make_unique<DictionaryEditorSettings>();
        try {
            dictionaryEditor_.words = wordsForEditor(*settings_.lexicon, *engine_);
            dictionaryEditor_.source = dictionarySourceId(*settings_.lexicon);
            dictionaryEditor_.prefix = "-page-" + std::to_string(++dictionaryEditor_.sequence) + "-";
            dialog->page.prefix = dictionaryEditor_.prefix;
            dialog->page.count = std::max<std::size_t>(
                1, (dictionaryEditor_.words.size() + dictionaryPageSize - 1) / dictionaryPageSize);
        } catch (const std::exception& error) {
            TD_WARN("config: could not open dictionary editor: " << error.what());
            return nullptr;
        }
        displayDialog_ = std::move(dialog);
    } else if (const auto offset = dictionaryPageOffset(
                   path, std::string(dictionaryEditorPath) + dictionaryEditor_.prefix,
                   dictionaryEditor_.words.size())) {
        auto dialog = std::make_unique<DictionaryPageSettings>();
        const auto& words = dictionaryEditor_.words;
        const auto end = std::min(*offset + dictionaryPageSize, words.size());
        dialog->words.setValue(std::vector<std::string>(words.begin() + *offset, words.begin() + end));
        displayDialog_ = std::move(dialog);
    } else {
        return nullptr;
    }
    return displayDialog_.get();
}

void Addon::setSubConfig(const std::string& path, const RawConfig& raw) {
#if TD_WITH_UINPUT
    if (path == "input-layout") {
        if (const auto* layout = raw.valueByPath("Layout"); !layout || !setInputLayout(*layout))
            TD_WARN("config: cannot assign the requested Fcitx layout to Trống Đồng");
        return;
    }
#endif
    RawConfig change;
    std::optional<std::vector<std::string>> savedWords;
    bool refreshPages = true;
    try {
        if (path == customKeymapPath) {
#if TD_ANDROID_CONFIG
            return;
#else
            CustomKeymapSettings popup;
            popup.load(raw);
            fcitx::marshallOption(*change.get("CustomKeymap/Bindings", true), *popup.bindings);
#endif
        } else if (path == appProfileEditorPath) {
            auto rows = raw;
            rows.get("AppProfiles", true);
            const auto profiles = profilesFromConfig(rows, {});
            fcitx::marshallOption(*change.get("AppProfiles", true), profileRows(profiles));
        } else if (path == lexiconEditorPath) {
            LexiconEditorSettings popup;
            popup.load(raw);
            fcitx::marshallOption(*change.get("Lexicon/Lexicon", true),
                                  lexiconOptionRows(*popup.entries));
        } else if (path == dictionaryModelPath) {
            const auto* source = raw.valueByPath("Source");
            const auto* before = raw.valueByPath("Before");
            const auto* text = raw.valueByPath("Text");
            const auto* restore = raw.valueByPath("Restore");
            const auto original = wordsForEditor(*settings_.lexicon, *engine_);
            if (!source || !before || *source != dictionarySourceId(*settings_.lexicon) ||
                *before != packDictionaryWords(original))
                throw std::invalid_argument("Dictionary changed; reopen the editor");
            if (restore && *restore == "True") {
                change.setValueByPath("Lexicon/EditedDictionaryFor", "");
                change.setValueByPath("Lexicon/EditedDictionaryWords", "");
            } else if (text) {
                savedWords = dictionaryChange(change, *settings_.lexicon, original,
                                              dictionaryTextWords(*text));
                if (!savedWords)
                    return;
                refreshPages = false;
            } else {
                return;
            }
        } else if (path == dictionaryAddPath) {
            DictionaryAddSettings popup;
            popup.load(raw);
            if (popup.word->empty())
                return;
            const auto original = wordsForEditor(*settings_.lexicon, *engine_);
            auto words = original;
            words.push_back(*popup.word);
            savedWords = dictionaryChange(change, *settings_.lexicon, original, words);
            if (!savedWords)
                return;
            refreshPages = dictionaryEditor_.source == dictionarySourceId(*settings_.lexicon) &&
                           dictionaryEditor_.words == original;
        } else if (path == dictionaryEditorPath) {
            DictionaryEditorSettings popup;
            popup.load(raw);
            if (*popup.restoreSource) {
                change.setValueByPath("Lexicon/EditedDictionaryFor", "");
                change.setValueByPath("Lexicon/EditedDictionaryWords", "");
            } else {
                return;
            }
        } else if (const auto offset = dictionaryPageOffset(
                       path, std::string(dictionaryEditorPath) + dictionaryEditor_.prefix,
                       dictionaryEditor_.words.size())) {
            if (!raw.get("Words"))
                return;
            const auto& original = dictionaryEditor_.words;
            if (dictionaryEditor_.source != dictionarySourceId(*settings_.lexicon) ||
                original != wordsForEditor(*settings_.lexicon, *engine_))
                throw std::invalid_argument("Dictionary changed; reopen the editor");
            DictionaryPageSettings popup;
            popup.load(raw);
            const auto first = original.begin() + *offset;
            const auto last = original.begin() + std::min(*offset + dictionaryPageSize, original.size());
            if (std::equal(first, last, popup.words->begin(), popup.words->end()))
                return;
            std::vector<std::string> words(original.begin(), first);
            words.insert(words.end(), popup.words->begin(), popup.words->end());
            words.insert(words.end(), last, original.end());
            savedWords = dictionaryChange(change, *settings_.lexicon, original, words);
            if (!savedWords)
                return;
        } else {
            return;
        }
    } catch (const std::exception& error) {
        TD_WARN("config: editor settings rejected: " << error.what());
        return;
    }
    if (loadSettings(change)) {
        if (savedWords && refreshPages)
            dictionaryEditor_.words = std::move(*savedWords);
        else if (savedWords || path == dictionaryEditorPath || path == dictionaryModelPath)
            dictionaryEditor_.prefix.clear();
        persistSettings();
    }
}

} // namespace td::frontend
