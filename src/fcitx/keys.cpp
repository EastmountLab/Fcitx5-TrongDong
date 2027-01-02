/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "addon.hpp"
#if TD_WITH_EBPF
#include "ebpf/client.hpp"
#endif
#include "log.hpp"
#include <chrono>
#include <fcitx-utils/key.h>
#include <fcitx/candidatelist.h>
#include <fcitx/inputcontext.h>
#include <fcitx/inputpanel.h>

namespace td::frontend {
using namespace fcitx;

namespace {
template <typename T>
void showStatus(T& instance, InputContext& context, const std::string& message) {
    if constexpr (requires { instance.showCustomInputMethodInformation(&context, message); })
        instance.showCustomInputMethodInformation(&context, message);
}
} // namespace

void Addon::keyEvent(const InputMethodEntry&, KeyEvent& e) {
    auto& ic = *e.inputContext();
    const auto key = e.key();
    if (!ic.hasFocus()) {
        return;
    }
    auto& s = *ic.propertyFor(&factory_);
    if (e.isRelease()) {
        TD_DEBUG("keys: release sym=" << key.sym() << " rawCode=" << e.rawKey().code());
        return;
    }
    if (!s.enabled || s.applying) {
        return;
    }
#if TD_WITH_UINPUT
    if (!s.uinputEcho.empty()) {
        const auto now =
            static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                      std::chrono::steady_clock::now().time_since_epoch())
                                      .count());
        if (now > s.uinputEchoUntilNs) {
            s.uinputEcho.clear();
        } else {
            const auto code = e.rawKey().code();
            if (code == s.uinputEcho.front() + 8) {
                s.uinputEcho.pop_front();
                return;
            }
            // With a Fcitx-only layout, the compositor may not identify
            // these generated level keys as modifiers. They are not user
            // commands and must not flush the active syllable.
            if (code == td::uinput::keyLevel3 + 8 || code == td::uinput::keyLevel5 + 8)
                return;
        }
    }
#endif
    if (key.isModifier())
        return;
#if TD_WITH_EBPF
    if (!s.ebpfEcho.empty()) {
        // Synthetic echoes that do return arrive within a few ms of
        // injection. Older entries belong to clients that inserted the
        // synthetic key directly (GTK Wayland, Chromium web fields) and
        // never echo it; without expiry they would swallow the user's next
        // identical physical press — the doubled-key (oo/dd/aa) failure.
        // Auto-repeat is always physical, never a synthetic echo.
        const auto nowNs = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch())
                .count());
        while (!s.ebpfEcho.empty() && nowNs - s.ebpfEcho.front().second > 75000000ULL)
            s.ebpfEcho.pop_front();
        if (!s.ebpfEcho.empty() && !e.rawKey().states().test(KeyState::Repeat)) {
            uint32_t token = 0;
            if (key.sym() == FcitxKey_BackSpace)
                token = 8U;
            else
                token = Key::keySymToUnicode(key.sym());
            if (token != 0U && token == s.ebpfEcho.front().first) {
                TD_DEBUG("delivery: ebpf echo swallowed token="
                         << token << " ageMs=" << (nowNs - s.ebpfEcho.front().second) / 1000000ULL);
                s.ebpfEcho.pop_front();
                // Let the application handle its own injected key event.
                return;
            }
            if (token != 0U) {
                TD_DEBUG("delivery: unexpected echo; cleared echo queue");
                s.ebpfEcho.clear();
            }
        }
    }
#endif
    if (!canEdit(ic, s)) {
#if TD_WITH_EBPF
        cancelEbpf(s);
#endif
        discardHeld(s);
        return;
    }
    if (handleShortcut(e, s))
        return;
#if TD_WITH_EBPF
    if (s.ebpfRequestId != 0 && !td::EbpfClient::instance().available()) {
        TD_WARN("delivery: daemon disconnected with an edit pending");
        settleHeldLiteral(ic, s);
        cancelEbpf(s);
        clear(ic, s);
        updateLane(ic, s, true);
        if (canEdit(ic, s) && requestedMode(&ic) == Mode::Ebpf)
            showStatus(*instance_, ic, label("Trống Đồng: daemon disconnected"));
    }
#endif
    const auto k = translateKey(key, s.hasSuggestions);
#if TD_WITH_EBPF
    if (s.ebpfRequestId != 0) {
        if (k == 8 || (k >= 32 && k <= 126)) {
            // The daemon has not answered the previous edit yet.  Queue the
            // key, but never swallow it: if the request is stuck (cancelled
            // or timed out) the application must still receive the key.
            enqueue(ic, s, {k, e.rawKey(), e.time(), true});
            e.filterAndAccept();
        } else {
            // Do not keep an edit pending across navigation, commands or
            // Escape; the original key remains available to the application.
            settleHeldLiteral(ic, s);
            cancelEbpf(s);
            clear(ic, s);
        }
        return;
    }
#endif
    if (s.hasSuggestions) {
        const auto list = ic.inputPanel().candidateList();
        if (list) {
            if (auto* pages = list->toPageable()) {
                if ((key.check(FcitxKey_Page_Down) && pages->hasNext()) ||
                    (key.check(FcitxKey_Page_Up) && pages->hasPrev())) {
                    if (key.sym() == FcitxKey_Page_Down)
                        pages->next();
                    else
                        pages->prev();
                    ic.updateUserInterface(UserInterfaceComponent::InputPanel);
                    e.filterAndAccept();
                    return;
                }
            }
            if (k >= TD_SUGGEST_1 && k <= TD_SUGGEST_3) {
                const auto index = static_cast<int>(k - TD_SUGGEST_1);
                if (index < list->size()) {
                    list->candidate(index).select(&ic);
                    e.filterAndAccept();
                }
                return;
            }
        }
    }
    if (k == TD_RAW_ESCAPE && e.rawKey().states().test(KeyState::Repeat)) {
        if (s.consumedRestoreEscape)
            e.filterAndAccept();
        return;
    }
    routeKey(e, s, k);
    s.consumedRestoreEscape = k == TD_RAW_ESCAPE && e.accepted();
}

static bool matches(const Key& key, const KeyList& keys) {
    return !keys.empty() && key.checkKeyList(keys);
}

bool Addon::handleShortcut(KeyEvent& e, Context& s) {
    auto& ic = *e.inputContext();
    const auto key = e.key();
    const bool repeat = e.rawKey().states().test(KeyState::Repeat);
    std::optional<uint8_t> mode;
    if (matches(key, *settings_.shortcuts->cycleModeKey)) {
        mode = TD_MODE_CYCLE;
    } else if (matches(key, *settings_.shortcuts->preeditKey)) {
        mode = 0;
    } else if (matches(key, *settings_.shortcuts->surroundingKey)) {
        mode = 1;
#if TD_WITH_EBPF
    } else if (matches(key, *settings_.ebpf->ebpfKey)) {
        mode = 2;
#endif
    }
    if (mode) {
        if (!repeat && setMode(&ic, *mode) && *mode == TD_MODE_CYCLE && ic.hasFocus()) {
            showStatus(*instance_, ic, modeAction_.shortText(&ic));
        }
        e.filterAndAccept();
        return true;
    }
    return false;
}

uint32_t Addon::translateKey(const Key& key, bool hasSuggestions) const {
    if (matches(key, *settings_.shortcuts->restoreKey))
        return key.check(FcitxKey_Escape) ? TD_RAW_ESCAPE : TD_RAW;
    if (matches(key, *settings_.shortcuts->macroKey))
        return TD_MACRO;
    if (hasSuggestions) {
        if (matches(key, *settings_.shortcuts->suggestion1Key))
            return TD_SUGGEST_1;
        if (matches(key, *settings_.shortcuts->suggestion2Key))
            return TD_SUGGEST_2;
        if (matches(key, *settings_.shortcuts->suggestion3Key))
            return TD_SUGGEST_3;
    }
    if (key.states().testAny(KeyStates{KeyState::Ctrl} | KeyState::Alt | KeyState::Super))
        return TD_FLUSH;
    if (key.sym() == FcitxKey_Escape)
        return TD_ESCAPE;
    if (key.sym() == FcitxKey_BackSpace)
        return 8;
    const auto u = Key::keySymToUnicode(key.sym());
    return u >= 32 && u <= 126 ? u : TD_FLUSH;
}

void Addon::routeKey(KeyEvent& e, Context& s, uint32_t k) {
    auto& ic = *e.inputContext();
    const bool ordered = k == 8 || k == TD_ESCAPE || k == TD_RAW_ESCAPE || (k >= 32 && k <= 126);
    if (!ordered) {
        // Navigation and shortcuts are never queued or replayed.
        drainKeys(ic, s);
        if (!s.heldKeys.empty()) {
            settleHeldLiteral(ic, s);
        }
    }
    if (ordered && !s.heldKeys.empty()) {
        enqueue(ic, s, {k, e.rawKey(), e.time(), requestedMode(&ic) == Mode::Ebpf});
        if (!s.echoDispatch || !s.echoDispatch->isEnabled() || ic.frontendName() != "wayland_v2") {
            drainKeys(ic, s);
        }
        e.filterAndAccept();
    } else {
        bool wait = false;
        if (deliver(ic, s, k, &wait, false, e.rawKey(), e.time())) {
            e.filterAndAccept();
        } else if (wait) {
            enqueue(ic, s, {k, e.rawKey(), e.time(), requestedMode(&ic) == Mode::Ebpf});
            e.filterAndAccept();
        }
    }
    updateLane(ic, s);
}

} // namespace td::frontend
