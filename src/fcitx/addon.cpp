/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "addon.hpp"
#include "status_icon.hpp"
#include "config/app_profiles.hpp"
#if TD_WITH_EBPF
#include "ebpf/client.hpp"
#include "log.hpp"
#endif
#include <fcitx-config/iniparser.h>
#include <fcitx/inputcontextmanager.h>
#include <fcitx/instance.h>
#include <fcitx/userinterfacemanager.h>
#if !TD_ANDROID_CONFIG
#include <fcitx-utils/misc.h>
#endif

namespace td::frontend {
using namespace fcitx;

Addon::Addon(Instance* instance) : instance_(instance) {
#if TD_WITH_EBPF
    ebpfDispatcher_.attach(&instance_->eventLoop());
#endif
    instance_->inputContextManager().registerProperty("trongdong_context", &factory_);
    setupModeActions();
    watchFrontendUpdates();
    setupCodecActions();
    setupMapActions();
#if !TD_ANDROID_CONFIG
    setupMenuSections();
#endif
    setupPreferenceActions();
    reloadConfig();
}

Addon::~Addon() {
#if TD_WITH_EBPF
    daemonLogTimer_.reset();
    shuttingDown_.store(true, std::memory_order_release);
    td::EbpfClient::instance().shutdown();
    ebpfDispatcher_.detach();
#endif
    unregisterPreferenceActions();
#if !TD_ANDROID_CONFIG
    auto& ui = instance_->userInterfaceManager();
    for (auto* action : {&appHeading_, &scopeSeparator_, &globalHeading_})
        ui.unregisterAction(action);
#endif
    for (auto& choice : choices_) {
        instance_->userInterfaceManager().unregisterAction(&choice);
    }
    instance_->userInterfaceManager().unregisterAction(&modeAction_);
    for (auto& choice : codecChoices_) {
        instance_->userInterfaceManager().unregisterAction(&choice);
    }
    instance_->userInterfaceManager().unregisterAction(&codecAction_);
    for (auto& choice : mapChoices_) {
        instance_->userInterfaceManager().unregisterAction(&choice);
    }
    instance_->userInterfaceManager().unregisterAction(&mapAction_);
}

std::string Addon::subMode(const InputMethodEntry&, InputContext&) {
    return label(config::MapToString(*settings_.typing->map));
}

std::string Addon::subModeIconImpl(const InputMethodEntry& entry, InputContext&) {
#if !TD_ANDROID_CONFIG
    if (!flatpakStatusIcon_.empty())
        return flatpakStatusIcon_;
    if (*settings_.appearance->icon != config::IconStyle::Original)
        return std::string(statusIconName(*settings_.appearance->icon, *settings_.appearance->customIcon));
#endif
    return entry.icon();
}

std::string Addon::label(std::string_view message) const {
    return ui::translate(ui::resolve(*settings_.appearance->language), message);
}

const Configuration* Addon::getConfig() const {
    const auto language = ui::resolve(*settings_.appearance->language);
    const ui::SchemaLanguageScope scope(language);
    if (!displaySettings_ || language != displayLanguage_) {
        displaySettings_ = std::make_unique<config::Settings>();
        displayLanguage_ = language;
    }
    *displaySettings_ = settings_;
    displaySettings_->lexicon.mutableValue()->editedDictionaryWords.setValue(std::string{});
#if TD_ANDROID_CONFIG
    populateAndroidEditors(*displaySettings_);
#endif
    return displaySettings_.get();
}

void Addon::setConfig(const RawConfig& conf) {
    auto main = conf;
#if !TD_ANDROID_CONFIG
    main.remove("CustomKeymap");
#endif
    main.remove("AppProfiles");
    if (const auto lexicon = main.get("Lexicon")) {
        lexicon->remove("Lexicon");
        lexicon->remove("EditedDictionaryFor");
        lexicon->remove("EditedDictionaryWords");
    }
#if TD_ANDROID_CONFIG
    if (!loadAndroidEditors(main))
        return;
#endif
    if (loadSettings(main, !TD_ANDROID_CONFIG))
        persistSettings();
}

void Addon::reloadConfig() {
    RawConfig config;
    readAsIni(config, config::configPath);
    if (config::restoreProfiles(config))
        loadSettings(config);
}

void Addon::persistSettings() {
    settings_.appProfiles.setValue(config::profileRows(td::appProfiles(*engine_)));
    config::saveSettings(settings_, td::appProfiles(*engine_));
}

bool Addon::loadSettings(const RawConfig& conf, bool allowIO) {
#if !TD_ANDROID_CONFIG
    const auto previousStyle = *settings_.appearance->icon;
    const std::string previousIcon(statusIconName(previousStyle, *settings_.appearance->customIcon));
#endif
    if (!config::applySettings(settings_, engine_.get(), conf, allowIO))
        return false;
#if TD_WITH_EBPF
    auto& client = td::EbpfClient::instance();
    constexpr std::array<uint8_t, td::keymaps.size()> wireModes{
        TD_EBPF_KEYMAP_AUTO, TD_EBPF_KEYMAP_EXTENDED,
    };
    std::vector<std::pair<std::string, uint8_t>> keymapApps;
    for (const auto& [id, pref] : td::appProfiles(*engine_)) {
        if (pref.keymap)
            keymapApps.emplace_back(id, wireModes[*pref.keymap]);
    }
    const auto configured = *settings_.ebpf->ebpfKeymap;
    client.setKeymapPolicy(wireModes[static_cast<size_t>(configured)], keymapApps);
    syncEbpf();
#endif
    updateAllModeActions();
#if !TD_ANDROID_CONFIG
    const auto style = *settings_.appearance->icon;
    const auto icon = statusIconName(style, *settings_.appearance->customIcon);
    const bool iconChanged = previousStyle != style || previousIcon != icon;
    if (fcitx::isInFlatpak() && (iconChanged || flatpakStatusIcon_.empty()))
        flatpakStatusIcon_ = exportStatusIcon(icon);
    if (iconChanged) {
        instance_->inputContextManager().foreachFocused([this](InputContext* ic) {
            if (ic->propertyFor(&factory_)->enabled)
                ic->updateUserInterface(UserInterfaceComponent::StatusArea);
            return true;
        });
    }
#endif
    return true;
}

#if TD_WITH_EBPF
void Addon::syncEbpf() {
    const bool active = td::ebpfConfigured(*engine_);
    if (active == ebpfActive_)
        return;
    auto& client = td::EbpfClient::instance();
    client.setActive(active);
    if (active) {
        constexpr uint64_t intervalUs = 250000;
        client.setLogLevel(static_cast<uint32_t>(td::tdLog().logLevel()));
        client.start();
        // SetLogRule runs on the Fcitx event loop and has no change callback.
        // Read the effective category on that same thread.
        daemonLogTimer_ = instance_->eventLoop().addTimeEvent(
            CLOCK_MONOTONIC, fcitx::now(CLOCK_MONOTONIC) + intervalUs, 1000,
            [](EventSourceTime* timer, uint64_t) {
                td::EbpfClient::instance().setLogLevel(static_cast<uint32_t>(td::tdLog().logLevel()));
                timer->setTime(fcitx::now(CLOCK_MONOTONIC) + intervalUs);
                timer->setOneShot();
                return true;
            });
        daemonLogTimer_->setOneShot();
    } else {
        daemonLogTimer_.reset();
    }
    ebpfActive_ = active;
}

void Addon::cancelEbpf(Context& s) {
    if (s.ebpfRequestId != 0) {
        td::EbpfClient::instance().cancel(s.ebpfRequestId);
        s.ebpfRequestId = 0;
    }
    s.ebpfEcho.clear();
}
#endif

} // namespace td::frontend
