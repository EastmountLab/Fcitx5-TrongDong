/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "addon.hpp"
#include "log.hpp"
#include <fcitx/inputcontext.h>
#include <fcitx/instance.h>
#include <fcitx/statusarea.h>
#include <chrono>

namespace td::frontend {
using namespace fcitx;

void Addon::watchFrontendUpdates() {
    constexpr std::array<EventType, 3> updates{
        EventType::InputContextCapabilityChanged,
        EventType::InputContextSurroundingTextUpdated,
        EventType::InputContextFocusOut,
    };
    for (size_t i = 0; i < updates.size(); ++i) {
        laneWatchers_[i] = instance_->watchEvent(updates[i], EventWatcherPhase::PostInputMethod,
                                                 [this](Event& e) { handleFrontendUpdate(e); });
    }
}

void Addon::syncPrivacy(InputContext& ic, Context& s) {
    const auto current = privacyState(ic, s);
    if (current == s.privacyState)
        return;
    s.privacyState = current;
#if TD_WITH_UINPUT
    s.uinputEcho.clear();
#endif
#if TD_WITH_EBPF
    cancelEbpf(s);
    s.ebpfLastInjectionNs = 0;
#endif
    if (s.applying) {
        discardHeld(s);
        td_context_reset(s.policy.get());
    } else {
        clear(ic, s);
    }
}

void Addon::handleFrontendUpdate(Event& e) {
    auto& ic = *static_cast<InputContextEvent&>(e).inputContext();
    auto& s = *ic.propertyFor(&factory_);
    if (e.type() == EventType::InputContextFocusOut) {
#if TD_WITH_UINPUT
        s.uinputEcho.clear();
#endif
#if TD_WITH_EBPF
        cancelEbpf(s);
#endif
        discardHeld(s);
        return;
    }
    if (s.enabled) {
        syncPrivacy(ic, s);
        if (isPrivate(ic) && !canEdit(ic, s)) {
            if (!s.applying)
                updateLane(ic, s);
            return;
        }
    }
    const bool reportedText = e.type() == EventType::InputContextSurroundingTextUpdated;
    if (reportedText)
        ++s.surroundingRevision;
    if (s.enabled) {
        // GTK may publish text and re-enable its Surrounding
        // capability in separate messages, in either order.
        if (s.applying) {
            s.observedWhileApplying = true;
        } else {
            auto f = frame(ic, s);
            td_observe(engine_.get(), s.policy.get(), &f);
        }
    }
    if (!s.applying) {
        if (!s.heldKeys.empty()) {
            dispatchAfterFrontendUpdate(ic, s, reportedText);
        }
        updateLane(ic, s);
    }
}

void Addon::activate(const InputMethodEntry&, InputContextEvent& e) {
    auto& ic = *e.inputContext();
    auto& s = *ic.propertyFor(&factory_);
    td_context_reset(s.policy.get());
    s.enabled = true;
    syncPrivacy(ic, s);
    if (!isPrivate(ic))
        TD_DEBUG("addon activate program=" + std::string(ic.program()) + " frontend=" + std::string(ic.frontendName()));
    syncMenuActions(ic, true);
    updateLane(ic, s, true);
}
void Addon::deactivate(const InputMethodEntry&, InputContextEvent& e) {
    auto& ic = *e.inputContext();
    auto& s = *ic.propertyFor(&factory_);
    // Fcitx has already committed the client preedit on focus-out, or
    // delegated that commit to the frontend via ClientUnfocusCommit.
    if (e.type() != EventType::InputContextFocusOut) {
        settleHeldLiteral(ic, s);
        deliver(ic, s, TD_SETTLE);
    } else {
#if TD_WITH_EBPF
        cancelEbpf(s);
#endif
    }
    clear(ic, s);
    s.enabled = false;
    if (!isPrivate(ic))
        TD_DEBUG("addon deactivate program=" + std::string(ic.program()));
    s.shownLane.reset();
    syncMenuActions(ic, false);
}
void Addon::reset(const InputMethodEntry&, InputContextEvent& e) {
    auto& ic = *e.inputContext();
    auto& s = *ic.propertyFor(&factory_);
    syncPrivacy(ic, s);
    if (!isPrivate(ic))
        TD_DEBUG("addon reset program=" + std::string(ic.program()));
    if (s.applying) {
        return;
    }
#if TD_WITH_UINPUT
    if (!s.uinputEcho.empty()) {
        const auto now = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
        if (now <= s.uinputEchoUntilNs)
            return;
        s.uinputEcho.clear();
    }
#endif
#if TD_WITH_EBPF
    if (s.ebpfRequestId != 0 || !s.ebpfEcho.empty()) {
        if (!isPrivate(ic))
            TD_DEBUG("addon reset ignored during eBPF echo");
        return;
    }
    if (s.ebpfLastInjectionNs != 0) {
        const uint64_t nowNs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
        if (nowNs >= s.ebpfLastInjectionNs && nowNs - s.ebpfLastInjectionNs < 100000000ULL) {
            if (!isPrivate(ic))
                TD_DEBUG("addon reset ignored shortly after eBPF injection");
            return;
        }
    }
#endif
    const auto current = frame(ic, s);
    if (s.enabled && td_defer_pending_reset(engine_.get(), s.policy.get(), &current)) {
        return;
    }
#if TD_WITH_EBPF
    cancelEbpf(s);
#endif
    clear(ic, s);
    updateLane(ic, s);
}

} // namespace td::frontend
