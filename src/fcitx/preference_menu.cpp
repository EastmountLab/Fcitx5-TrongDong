/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "addon.hpp"
#include "config/app_profiles.hpp"
#include "policy/snapshot.hpp"
#include <algorithm>
#include <fcitx/inputcontext.h>
#include <fcitx/inputcontextmanager.h>
#include <fcitx/userinterfacemanager.h>
#include <span>

namespace td::frontend {
#if !TD_ANDROID_CONFIG
void Addon::setupMenuSections() {
    auto& ui = instance_->userInterfaceManager();
    appHeading_.text = [this](InputContext* ic) {
        if (!ic)
            return std::string{};
        return label("App: ") + std::string(td::application(frame(*ic)));
    };
    globalHeading_.text = [this](InputContext*) { return label("Global settings"); };
    scopeSeparator_.setSeparator(true);
    ui.registerAction("trongdong-app-heading", &appHeading_);
    ui.registerAction("trongdong-scope-separator", &scopeSeparator_);
    ui.registerAction("trongdong-global-heading", &globalHeading_);
}
#endif

void Addon::setupPreferenceActions() {
    using namespace config;
    auto& ui = instance_->userInterfaceManager();
    const auto add = [this, &ui](std::string name, std::string path, const char* title,
                                 const char* iconName, std::function<size_t()> read,
                                 std::span<const char* const> values,
                                 bool ebpfOnly = false, bool toggle = false) {
        auto group = std::make_unique<PreferenceActions>();
        group->ebpfOnly = ebpfOnly;
        group->parent.setMenu(&group->menu);
        group->parent.iconName = iconName;
        group->parent.text = [this, title, read, values](InputContext*) {
            return label(title) + ": " + label(values[read()]);
        };
        ui.registerAction(name, &group->parent);
        for (size_t i = 0; i < std::size(values); ++i) {
            auto action = std::make_unique<ModeAction>();
            const auto value = i;
            const auto caption = values[i];
            action->setCheckable(true);
            action->iconName = iconName;
            action->text = [this, caption, read, value](InputContext*) {
#if TD_ANDROID_CONFIG
                if (read() == value)
                    return "✓ " + label(caption);
#endif
                return label(caption);
            };
            action->checked = [read, value](InputContext*) { return read() == value; };
            action->click = [this, read, value, path, caption, toggle](InputContext* ic) {
                if (read() == value)
                    return;
                if (toggle)
                    setMenuOption(ic, path, value ? "True" : "False");
                else
                    setMenuOption(ic, path, caption);
            };
            ui.registerAction(name + "-" + std::to_string(i), action.get());
            group->menu.addAction(action.get());
            group->choices.push_back(std::move(action));
        }
        preferenceActions_.push_back(std::move(group));
    };
    static constexpr const char* toggle[]{"Off", "On"};
    static constexpr const char* toneStyles[]{"hòa, thủy", "hoà, thuỷ"};
    static constexpr const char* backspaceStyles[]{"Undo keystroke", "Delete visible character"};
    add(
        "trongdong-syllables", "Typing/SyllableHandling", "Syllable handling",
        menuIcon("view-list-text", "character-set"),
        [this] { return static_cast<size_t>(*settings_.typing->syllableHandling); },
        _SyllableHandling_Names);
    add(
        "trongdong-spelling", "Typing/Spelling", "Spelling check",
        "tools-check-spelling",
        [this] { return static_cast<size_t>(*settings_.typing->spell); }, _Spell_Names);
    add(
        "trongdong-pending", "Typing/PendingTone", "Tone before vowel",
        menuIcon("format-text-superscript", "character-set"),
        [this] { return static_cast<size_t>(*settings_.typing->pending); }, _Pending_Names);
    add(
        "trongdong-tone-style", "Typing/ModernTone", "Tone style",
        menuIcon("format-text-italic", "character-set"),
        [this] { return static_cast<size_t>(*settings_.typing->modern); }, toneStyles, false, true);
    add(
        "trongdong-backspace", "Typing/GraphemeBackspace", "Backspace",
        menuIcon("edit-clear", "document-edit"),
        [this] { return static_cast<size_t>(*settings_.typing->graphemeBackspace); },
        backspaceStyles, false, true);
    add(
        "trongdong-foreign-onset", "Typing/ForeignOnset", "Foreign onsets",
        menuIcon("format-text-direction-ltr", "character-set"),
        [this] { return static_cast<size_t>(*settings_.typing->foreignOnset); }, toggle, false,
        true);
    add(
        "trongdong-dictionary", "Lexicon/CommonDictionary", "Dictionary",
        menuIcon("help-contents", "edit-find"),
        [this] { return static_cast<size_t>(*settings_.lexicon->commonDictionary); }, toggle, false,
        true);
#if !TD_ANDROID_CONFIG
    add(
        "trongdong-language", "Appearance/Language", "Interface language",
        "preferences-desktop-locale",
        [this] { return static_cast<size_t>(*settings_.appearance->language); },
        td::ui::_Language_Names);
#endif
    const auto addScoped = [this, &ui](const char* name, const char* title, const char* iconName,
                                       std::span<const std::string_view> values, AppField field,
                                       const char* globalPath, std::function<size_t()> global,
                                       std::span<const char* const> globalNames, bool ebpfOnly = false) {
        auto group = std::make_unique<PreferenceActions>();
        group->ebpfOnly = ebpfOnly;
        group->appScoped = true;
        group->hasGlobal = globalPath != nullptr;
        const auto effective = [this, field, global](InputContext* ic) -> size_t {
            return appMenuValue(ic, field).value_or(static_cast<uint8_t>(global()));
        };
        group->parent.setMenu(&group->menu);
        group->parent.iconName = iconName;
        group->parent.text = [this, title, values, effective](InputContext* ic) {
            return label(title) + ": " + label(values[effective(ic)]);
        };
        ui.registerAction(name, &group->parent);
        if (globalPath) {
            group->globalMenu = std::make_unique<Menu>();
            group->globalParent = std::make_unique<ModeAction>();
            group->globalParent->setMenu(group->globalMenu.get());
            group->globalParent->text = group->parent.text;
            group->globalParent->iconName = iconName;
            ui.registerAction(std::string(name) + "-default", group->globalParent.get());
        }
        for (size_t i = 0; i < values.size(); ++i) {
            auto choice = std::make_unique<ModeAction>();
            const auto value = static_cast<uint8_t>(i);
            choice->setCheckable(true);
            choice->iconName = iconName;
            choice->text = [this, caption = values[i], effective, value](InputContext* ic) {
#if TD_ANDROID_CONFIG
                if (effective(ic) == value)
                    return "✓ " + label(caption);
#else
                (void)effective;
                (void)value;
                (void)ic;
#endif
                return label(caption);
            };
            choice->checked = [effective, value](InputContext* ic) {
                return effective(ic) == value;
            };
            choice->click = [this, value, field, globalPath, globalNames](InputContext* ic) {
                if (ic && !td::application(frame(*ic)).empty())
                    setAppMenuValue(ic, field, value);
                else if (globalPath)
                    setMenuOption(ic, globalPath, globalNames[value]);
            };
            ui.registerAction(std::string(name) + "-" + std::to_string(i), choice.get());
            group->menu.addAction(choice.get());
            if (group->globalMenu)
                group->globalMenu->addAction(choice.get());
            group->choices.push_back(std::move(choice));
        }
        auto inherit = std::make_unique<ModeAction>();
        inherit->text = [this](InputContext*) { return label("Use default for this app"); };
        inherit->iconName = defaultMenuIcon;
        inherit->click = [this, field](InputContext* ic) {
            setAppMenuValue(ic, field, std::nullopt);
        };
        ui.registerAction(std::string(name) + "-inherit", inherit.get());
        group->menu.addAction(inherit.get());
        group->inherit = std::move(inherit);
        preferenceActions_.push_back(std::move(group));
    };
    static constexpr const char* boolNames[]{"False", "True"};
    addScoped("trongdong-restore", "Restore invalid input", defaultMenuIcon,
              td::restoreModes, &AppPreference::restore, "Typing/Restore",
              [this] { return static_cast<size_t>(*settings_.typing->restore); }, _Restore_Names);
    addScoped("trongdong-macros", "Auto-expand macros", menuIcon("go-jump", "document-edit"),
              td::profileToggles, &AppPreference::macrosAuto, "Lexicon/MacrosAuto",
              [this] { return static_cast<size_t>(*settings_.lexicon->macrosAuto); }, boolNames);
    addScoped("trongdong-suggestions", "Word suggestions", "edit-find",
              td::profileToggles, &AppPreference::suggestions, "Lexicon/Suggestions",
              [this] { return static_cast<size_t>(*settings_.lexicon->suggestions); }, boolNames);
#if TD_WITH_EBPF
    addScoped(
        "trongdong-fallback", "Fallback", "go-previous", td::fallbacks, &AppPreference::fallback,
        "Ebpf/DefaultFallback", [this] { return static_cast<size_t>(*settings_.ebpf->fallback); },
        _Fallback_Names, true);
    addScoped(
        "trongdong-keymap", "eBPF Wayland keymap", "input-keyboard", td::keymaps, &AppPreference::keymap,
        "Ebpf/EbpfKeymap", [this] { return static_cast<size_t>(*settings_.ebpf->ebpfKeymap); },
        _EbpfKeymap_Names, true);
    addScoped("trongdong-nfd-erase", "eBPF NFD erase unit", "edit-clear", td::eraseUnits, &AppPreference::erase,
              nullptr, [] { return size_t{1}; }, {}, true);
    add(
        "trongdong-keymap-layout", "Ebpf/KeymapLayout", "Keymap layout",
        "view-list-details",
        [this] { return static_cast<size_t>(*settings_.ebpf->keymapLayout); }, _KeymapLayout_Names,
        true);
    add(
        "trongdong-rebind-preset", "Ebpf/EbpfRebindPreset", "eBPF sacrificed keys",
        "edit-clear",
        [this] { return static_cast<size_t>(*settings_.ebpf->ebpfRebindPreset); },
        _EbpfRebindPreset_Names, true);
#endif
}

void Addon::setMenuOption(InputContext* ic, std::string_view path, std::string_view value) {
    if (!ic || !ic->hasFocus())
        return;
    const auto& context = *ic->propertyFor(&factory_);
    if (!context.enabled || context.applying) {
        return;
    }
    // Settle pending composition before applying a global setting.
    instance_->inputContextManager().foreachFocused([this](InputContext* focused) {
        auto& s = *focused->propertyFor(&factory_);
        if (s.enabled && !s.applying) {
            settleHeldLiteral(*focused, s);
            deliver(*focused, s, TD_SETTLE);
        }
        return true;
    });
    fcitx::RawConfig change;
    change.setValueByPath(std::string(path), std::string(value));
    if (loadSettings(change)) {
        persistSettings();
    }
}

std::optional<uint8_t> Addon::appMenuValue(InputContext* ic, AppField field) const {
    const auto& profiles = td::appProfiles(*engine_);
    if (ic) {
        const auto it = profiles.find(td::application(frame(*ic)));
        if (it != profiles.end())
            return it->second.*field;
    }
    return {};
}

void Addon::setAppMenuValue(InputContext* ic, AppField field, std::optional<uint8_t> value) {
    const bool typing = field == &AppPreference::restore || field == &AppPreference::macrosAuto ||
                        field == &AppPreference::suggestions;
    if (!ic || !ic->hasFocus())
        return;
#if TD_WITH_EBPF
    if (!typing && requestedMode(ic) != Mode::Ebpf)
        return;
#endif
    auto& context = *ic->propertyFor(&factory_);
    const auto app = td::application(frame(*ic));
    if (!context.enabled || context.applying || app.empty() || appMenuValue(ic, field) == value)
        return;
    if (typing) {
        settleHeldLiteral(*ic, context);
        deliver(*ic, context, TD_SETTLE);
    }
    auto profiles = td::appProfiles(*engine_);
    auto& pref = profiles[std::string(app)];
    pref.*field = value;
    if (pref.empty())
        profiles.erase(std::string(app));
    fcitx::RawConfig change;
    fcitx::marshallOption(*change.get("AppProfiles", true), config::profileRows(profiles));
    if (loadSettings(change))
        persistSettings();
}

void Addon::updatePreferenceActions(InputContext& ic) {
    syncMenuActions(ic, true);
    for (auto& group : preferenceActions_) {
        group->parent.update(&ic);
        if (group->globalParent)
            group->globalParent->update(&ic);
        for (auto& choice : group->choices)
            choice->update(&ic);
    }
}

void Addon::syncMenuActions(InputContext& ic, bool active) {
    using fcitx::StatusGroup;
    const bool hasApp = !td::application(frame(ic)).empty();
#if TD_WITH_EBPF
    const bool showEbpf = active && requestedMode(&ic) == Mode::Ebpf;
#endif
    std::vector<fcitx::Action*> local, global{&mapAction_};
    auto& output = hasApp ? local : global;
    output.insert(output.begin(), {&modeAction_, &codecAction_});
    for (auto& group : preferenceActions_) {
#if TD_WITH_EBPF
        if (group->ebpfOnly && !showEbpf)
            continue;
#endif
        if (group->appScoped && hasApp) {
            local.push_back(&group->parent);
            continue;
        }
        if (!group->hasGlobal)
            continue;
        if (group->globalParent) {
            global.push_back(group->globalParent.get());
            continue;
        }
        global.push_back(&group->parent);
    }
    std::vector<fcitx::Action*> expected;
    if (active) {
#if !TD_ANDROID_CONFIG
        if (!local.empty())
            expected.push_back(&appHeading_);
#endif
        expected.insert(expected.end(), local.begin(), local.end());
#if !TD_ANDROID_CONFIG
        if (!local.empty())
            expected.push_back(&scopeSeparator_);
        expected.push_back(&globalHeading_);
#endif
        expected.insert(expected.end(), global.begin(), global.end());
    }
    const auto owned = [this](fcitx::Action* action) {
        if (action == &modeAction_ || action == &codecAction_ || action == &mapAction_)
            return true;
#if !TD_ANDROID_CONFIG
        if (action == &appHeading_ || action == &scopeSeparator_ || action == &globalHeading_)
            return true;
#endif
        return std::ranges::any_of(preferenceActions_, [action](const auto& group) {
            if (action == group->globalParent.get())
                return true;
            return action == &group->parent;
        });
    };
    auto& status = ic.statusArea();
    auto current = status.actions(StatusGroup::InputMethod);
    std::erase_if(current, [&](auto* action) { return !owned(action); });
    if (current == expected)
        return;
    for (auto* action : current)
        status.removeAction(action);
    for (auto* action : expected)
        status.addAction(StatusGroup::InputMethod, action);
}

void Addon::unregisterPreferenceActions() {
    auto& ui = instance_->userInterfaceManager();
    for (auto& group : preferenceActions_) {
        if (group->globalParent)
            ui.unregisterAction(group->globalParent.get());
        if (group->inherit)
            ui.unregisterAction(group->inherit.get());
        for (auto& choice : group->choices)
            ui.unregisterAction(choice.get());
        ui.unregisterAction(&group->parent);
    }
}
} // namespace td::frontend
