/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "addon.hpp"
#if TD_WITH_EBPF
#include "ebpf/client.hpp"
#include "policy/snapshot.hpp"
#endif
#include "log.hpp"
#include <cerrno>
#include <fcitx-utils/utf8.h>
#include <fcitx/inputcontext.h>
#include <fcitx/instance.h>
#include <string_view>
#include <chrono>

namespace td::frontend {
using namespace fcitx;

bool Addon::deliver(InputContext& ic, Context& s, uint32_t k, bool* wait, bool explicitEcho,
                    std::optional<Key> raw, int time, bool fallbackOnly) {
    const HeldKey key{k, raw, time};
    bool retryFallback = false;
    const bool handled = deliverOnce(ic, s, key, wait, explicitEcho, fallbackOnly, retryFallback);
    if (retryFallback && !fallbackOnly && canEdit(ic, s))
        return deliverOnce(ic, s, key, wait, explicitEcho, true, retryFallback);
    return handled;
}

bool Addon::deliverOnce(InputContext& ic, Context& s, HeldKey key, bool* wait, bool explicitEcho,
                        [[maybe_unused]] bool fallbackOnly, bool& retryFallback) {
    retryFallback = false;
    if (s.applying) {
        return false;
    }
    auto f = frame(ic, s, explicitEcho);
#if TD_WITH_EBPF
    markDaemonAvailability(f, s);
    if (fallbackOnly)
        f.flags |= TD_DAEMON_UNAVAILABLE;
    const auto origin = static_cast<Lane>(td_lane(engine_.get(), s.policy.get(), &f));
#endif
    TdPlan p;
    const int stepRc = td_step_bridge(engine_.get(), s.policy.get(), &f, key.token, &p);
    if (stepRc == 0) {
        if (!isPrivate(ic))
            TD_ERROR("delivery: core did not produce an edit plan");
        return false;
    }
    if (p.wait_snapshot && !p.replace_selection) {
        if (wait) {
            *wait = true;
        }
        return false;
    }
    if (p.commit_len > sizeof(p.commit) || p.preedit_len > sizeof(p.preedit) ||
        p.suggestions_len > sizeof(p.suggestions)) {
        if (!isPrivate(ic))
            TD_ERROR("delivery: edit plan exceeds frontend buffer bounds");
        clear(ic, s);
        return false;
    }
    struct Guard {
        TdEngine* engine;
        InputContext& ic;
        Context& s;
        ~Guard() {
            s.applying = false;
            if (s.observedWhileApplying && s.enabled && ic.hasFocus()) {
                auto f = frame(ic, s);
                td_observe(engine, s.policy.get(), &f);
            }
            s.observedWhileApplying = false;
        }
    } guard{engine_.get(), ic, s};
    s.applyingPrivacy = privacyState(ic, s);
    s.applying = true;
#if TD_WITH_EBPF
    const auto lane = static_cast<Lane>(td_lane(engine_.get(), s.policy.get(), &f));
    // Official Preedit/Surrounding plans stay in Fcitx, including a final
    // Surrounding echo that arrives after the daemon becomes available.
    if (p.from_ebpf) {
        if (origin == Lane::Ebpf && lane == Lane::Ebpf && requestedMode(&ic) == Mode::Ebpf &&
            !p.surrounding_edit && !p.erase_after && !p.preedit_len) {
            key.awaitingEbpf = true;
            if (const auto result = applyEbpf(ic, s, p, key); result.has_value())
                return *result;
        }
        if (!fallbackOnly) {
            retryFallback = true;
            return false;
        }
        clear(ic, s);
        return false;
    }
#endif
    const bool replacesText = p.surrounding_edit || p.erase || p.erase_after || p.replace_selection;
    const auto completionApp = p.replace_selection && p.wait_snapshot
        ? std::optional{copy(f.app)} : std::nullopt;
    const auto consumed =
        replacesText ? applySurrounding(ic, s, f, p, explicitEcho) : applyPreedit(ic, s, p);
    if (consumed && p.wait_snapshot) {
        s.completionWaitApp = completionApp;
        if (wait)
            *wait = true;
        dispatchAfterFrontendUpdate(ic, s, s.observedWhileApplying);
        return false; // Queue this key until the cleared selection is confirmed.
    }
    return consumed;
}

#if TD_WITH_EBPF
std::optional<bool> Addon::applyEbpf(InputContext& ic, Context& s, const TdPlan& p,
                                    HeldKey key) {
    if (key.token == TD_FLUSH) {
        // A modifier shortcut (Ctrl/Alt/Super) is not an edit.  Injecting the
        // pending word here would emit wl_keyboard.modifiers(0) before the
        // keys and clear the client's modifier state, so the application
        // would never see the shortcut (Ctrl+V pasted nothing).  Drop the
        // composition state and let the key reach the application.
        clear(ic, s);
        return false;
    }
    if (p.erase == 0 && p.commit_len == 0) {
        return p.consume != 0;
    }
    auto& client = td::EbpfClient::instance();
    std::u32string text;
    const std::string_view commit(p.commit, p.commit_len);
    for (const uint32_t ch : fcitx::utf8::MakeUTF8CharRange(commit)) {
        text.push_back(static_cast<char32_t>(ch));
    }
    const uint64_t requestId = client.nextRequestId();
    const uint64_t focusGeneration = client.focusGeneration();
    s.ebpfRequestId = requestId;
    s.ebpfLastInjectionNs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
    s.ebpfEcho.clear();
    // Frontends other than native Wayland text-input echo synthetic keys back
    // through Fcitx. Track the exact press sequence the daemon is about to
    // emit so those echoes can be ignored instead of retyped.
    if (ic.frontendName() != "wayland_v2") {
        for (uint32_t i = 0; i < p.erase; ++i)
            s.ebpfEcho.push_back(8U);
        for (const uint32_t ch : fcitx::utf8::MakeUTF8CharRange(commit))
            s.ebpfEcho.push_back(ch);
    }
    auto icRef = ic.watch();
    const bool consumed = p.consume != 0;
    const bool started =
        client.emitAsync(requestId, p.erase, std::move(text), [this, icRef, requestId, key, consumed, focusGeneration](int result) {
            if (shuttingDown_.load(std::memory_order_acquire)) {
                return;
            }
            ebpfDispatcher_.schedule([this, icRef, requestId, result, key, consumed, focusGeneration] {
                if (!icRef.isValid()) {
                    return;
                }
                auto* ic = icRef.get();
                auto& s = *ic->propertyFor(&factory_);
                if (s.ebpfRequestId != requestId) {
                    return;
                }
                s.ebpfRequestId = 0;
                if (result != 0) {
                    s.ebpfEcho.clear();
                    TD_WARN("delivery: daemon edit failed (id=" << requestId << ", status=" << result << "); using the fallback lane");
                    // The daemon cannot edit this focus epoch (no acquired
                    // client socket, focus moved, or it is gone): remember it
                    // and replay the key through the configured fallback lane
                    // instead of dropping the text.
                    s.ebpfFailedFocusGen = focusGeneration;
                    if (!canEdit(*ic, s)) {
                        discardHeld(s);
                        return;
                    }
                    // Only preflight rejection guarantees no event was sent.
                    // An unconsumed key already passed through the frontend.
                    if (!consumed || (result != -EAGAIN && result != -EINVAL)) {
                        settleHeldLiteral(*ic, s);
                        clear(*ic, s);
                        updateLane(*ic, s, true);
                        return;
                    }
                    bool wait = false;
                    const bool handled = deliver(*ic, s, key.token, &wait, false, key.raw,
                                                 key.time, true);
                    if (!handled && wait && canEdit(*ic, s)) {
                        enqueue(*ic, s, key, true);
                    } else if (!handled && key.raw && canEdit(*ic, s)) {
                        ic->forwardKey(*key.raw, false, key.time);
                    }
                    if (!wait)
                        drainKeys(*ic, s);
                    updateLane(*ic, s, true);
                    return;
                }
                if (s.enabled && ic->hasFocus()) {
                    drainKeys(*ic, s);
                    updateLane(*ic, s);
                }
            });
        }, 0U, focusGeneration);
    if (!started) {
        TD_WARN("delivery: daemon did not accept the edit request");
        s.ebpfRequestId = 0;
        s.ebpfEcho.clear();
        s.ebpfFailedFocusGen = focusGeneration;
        return std::nullopt;
    }
    return consumed;
}
#endif

} // namespace td::frontend
