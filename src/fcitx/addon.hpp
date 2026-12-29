/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#if TD_WITH_UINPUT
#include "uinput/client.hpp"
#include "input_layout.hpp"
#endif
#include "config/settings.hpp"
#include "context.hpp"
#include "menu_action.hpp"
#include "policy/codec.hpp"
#include "policy/profiles.hpp"
#include <array>
#include <atomic>
#include <fcitx-utils/eventdispatcher.h>
#include <fcitx-utils/handlertable.h>
#include <fcitx/inputmethodengine.h>
#include <fcitx/instance.h>
#include <fcitx/menu.h>
#include <memory>

// Optional interface used by the Android host for an explicit tap.
FCITX_ADDON_DECLARE_FUNCTION(Addon, androidReopenKey, bool(fcitx::InputContext*, uint32_t));
FCITX_ADDON_DECLARE_FUNCTION(Addon, androidReopenEcho,
                             bool(fcitx::InputContext*, const std::vector<uint32_t>&,
                                  const std::string&, uint32_t));

namespace td::frontend {
using config::Mode;
using fcitx::EventHandler;
using fcitx::FactoryFor;
using fcitx::HandlerTableEntry;
using fcitx::InputContext;
using fcitx::Instance;
using fcitx::Menu;

class Addon final : public fcitx::InputMethodEngineV2 {
  public:
    explicit Addon(fcitx::Instance*);
    ~Addon() override;
    std::string subMode(const fcitx::InputMethodEntry&, InputContext&) override;
    std::string subModeIconImpl(const fcitx::InputMethodEntry&, InputContext&) override;
    const fcitx::Configuration* getConfig() const override;
    void setConfig(const fcitx::RawConfig&) override;
    const fcitx::Configuration* getSubConfig(const std::string&) const override;
    void setSubConfig(const std::string&, const fcitx::RawConfig&) override;
    void reloadConfig() override;
    void activate(const fcitx::InputMethodEntry&, fcitx::InputContextEvent&) override;
    void deactivate(const fcitx::InputMethodEntry&, fcitx::InputContextEvent&) override;
    void reset(const fcitx::InputMethodEntry&, fcitx::InputContextEvent&) override;
    void keyEvent(const fcitx::InputMethodEntry&, fcitx::KeyEvent&) override;

  private:
    bool androidReopenKey(InputContext*, uint32_t);
    FCITX_ADDON_EXPORT_FUNCTION(Addon, androidReopenKey);
    bool androidReopenEcho(InputContext*, const std::vector<uint32_t>&, const std::string&, uint32_t);
    FCITX_ADDON_EXPORT_FUNCTION(Addon, androidReopenEcho);
    Mode requestedMode(InputContext* ic);
    Lane effectiveLane(InputContext* ic);
#if TD_WITH_EBPF
    void markDaemonAvailability(TdFrame&, const Context&);
#endif
    void updateLane(InputContext& ic, Context& s, bool force = false);
    void updateAllModeActions();
    bool setMode(InputContext* ic, uint8_t mode);
#if TD_WITH_UINPUT
    bool setInputLayout(const std::string&);
    FCITX_ADDON_EXPORT_FUNCTION(Addon, setInputLayout);
    std::string inputLayout();
    FCITX_ADDON_EXPORT_FUNCTION(Addon, inputLayout);
    bool uinputAvailable();
    void scheduleUinputLayout();
    std::unique_ptr<fcitx::EventSource> uinputLayoutUpdate_;
    std::optional<std::pair<std::string, std::string>> uinputLayoutAttempt_;
    std::optional<bool> applyUinput(InputContext& ic, Context& s, const TdPlan& p, HeldKey key);
    std::unique_ptr<td::uinput::Client> uinput_;
#endif
    uint8_t requestedCodec(InputContext* ic) const;
    void setCodec(InputContext* ic, uint8_t value);
    void setupCodecActions();
    void setupMapActions();
    void updateMapActions(InputContext&);
    void setInputMap(InputContext*, config::Map);
    void setMenuOption(InputContext*, std::string_view path, std::string_view value);
#if !TD_ANDROID_CONFIG
    void setupMenuSections();
#endif
    void setupPreferenceActions();
    using AppField = std::optional<uint8_t> AppPreference::*;
    std::optional<uint8_t> appMenuValue(InputContext*, AppField) const;
    void setAppMenuValue(InputContext*, AppField, std::optional<uint8_t>);
    void updatePreferenceActions(InputContext&);
    void syncMenuActions(InputContext&, bool active);
    void unregisterPreferenceActions();
    void setPreedit(InputContext& ic, std::string_view shown);
    void setSuggestions(InputContext& ic, Context& s, std::string_view shown);
    void clear(InputContext& ic, Context& s);
    bool deliver(InputContext& ic, Context& s, uint32_t k, bool* wait = nullptr,
                 bool explicitEcho = false, std::optional<fcitx::Key> raw = {}, int time = 0,
                 bool fallbackOnly = false);
    bool deliverOnce(InputContext&, Context&, HeldKey, bool* wait, bool explicitEcho,
                     bool fallbackOnly, bool& retryFallback);
    bool applyPreedit(InputContext&, Context&, const TdPlan&);
    bool applySurrounding(InputContext&, Context&, const TdFrame&, const TdPlan&,
                          bool explicitEcho);
    bool commitFcitx(InputContext&, Context&, const TdPlan&, bool clearPreedit, bool withCursor);
    bool finishFcitxPlan(InputContext&, Context&, const TdPlan&, bool changed);
#if TD_WITH_EBPF
    std::optional<bool> applyEbpf(InputContext&, Context&, const TdPlan&, HeldKey key);
    void cancelEbpf(Context&);
    void syncEbpf();
#endif
    static void discardHeld(Context& s);
    void dispatchAfterFrontendUpdate(InputContext& ic, Context& s, bool reportedText);
    bool mayUseHeld(const InputContext& ic, const Context& s) const;
    void settleHeldLiteral(InputContext& ic, Context& s);
    void armEchoTimeout(InputContext& ic, Context& s);
    void enqueue(InputContext& ic, Context& s, HeldKey key, bool first = false);
    void drainKeys(InputContext& ic, Context& s, bool explicitEcho = false);
    void setupModeActions();
    void watchFrontendUpdates();
    void handleFrontendUpdate(fcitx::Event&);
#if TD_ANDROID_CONFIG
    void populateAndroidEditors(config::Settings&) const;
    bool loadAndroidEditors(fcitx::RawConfig&) const;
#endif
    void persistSettings();
    bool loadSettings(const fcitx::RawConfig&, bool allowIO = false);
    void syncPrivacy(InputContext&, Context&);
    bool handleShortcut(fcitx::KeyEvent&, Context&);
    uint32_t translateKey(const fcitx::Key&, bool hasSuggestions) const;
    void routeKey(fcitx::KeyEvent&, Context&, uint32_t);

    Instance* instance_;
    std::unique_ptr<TdEngine, decltype(&td_engine_free)> engine_{td_engine_new(), td_engine_free};
    FactoryFor<Context> factory_{[this](InputContext&) { return new Context(engine_.get()); }};
    std::string label(std::string_view) const;
    config::Settings settings_;
    mutable std::unique_ptr<config::Settings> displaySettings_;
    mutable ui::Language displayLanguage_ = ui::Language::System;
    mutable std::unique_ptr<fcitx::Configuration> displayDialog_;
    struct DictionaryEditorSession {
        uint64_t sequence = 0;
        std::string prefix;
        std::string source;
        std::vector<std::string> words;
    };
    mutable DictionaryEditorSession dictionaryEditor_;
    struct PreferenceActions {
        bool ebpfOnly = false;
        bool directOnly = false;
        bool appScoped = false;
        bool hasGlobal = true;
        std::unique_ptr<Menu> globalMenu;
        std::unique_ptr<ModeAction> globalParent, inherit;
        Menu menu;
        ModeAction parent;
        std::vector<std::unique_ptr<ModeAction>> choices;
    };
    std::vector<std::unique_ptr<PreferenceActions>> preferenceActions_;
#if !TD_ANDROID_CONFIG
    std::string flatpakStatusIcon_;
    ModeAction appHeading_, scopeSeparator_, globalHeading_;
#endif
    Menu modeMenu_;
    ModeAction modeAction_;
    std::array<ModeAction, td::modes.size() + 1> choices_;
    Menu mapMenu_;
    ModeAction mapAction_;
    std::array<ModeAction, td::mapTelex + 1> mapChoices_;
    Menu codecMenu_;
    ModeAction codecAction_;
    std::array<ModeAction, td::codecNames.size() + 1> codecChoices_;
    std::array<std::unique_ptr<HandlerTableEntry<EventHandler>>, 3> laneWatchers_;
#if TD_WITH_EBPF
    fcitx::EventDispatcher ebpfDispatcher_;
    std::atomic<bool> shuttingDown_{false};
    bool ebpfActive_ = false;
#endif
};

} // namespace td::frontend
