/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "addon.hpp"
#include "frontend/edit_sink.hpp"
#include "frontend/transport.hpp"
#if TD_WITH_EBPF
#include "ebpf/client.hpp"
#include "policy/snapshot.hpp"
#endif
#include "log.hpp"
#include <cerrno>
#include <chrono>
#include <fcitx/inputcontext.h>
#include <fcitx/instance.h>
#include <string_view>

namespace td::frontend {
using namespace fcitx;

bool Addon::deliver(InputContext& ic, Context& s, uint32_t k, bool* wait, bool explicitEcho,
                    std::optional<Key> raw, int time, bool fallbackOnly, bool allowPassthrough) {
    const HeldKey key{k, raw, time};
    bool retryFallback = false;
    const bool handled =
        deliverOnce(ic, s, key, wait, explicitEcho, fallbackOnly, retryFallback, allowPassthrough);
    if (retryFallback && !fallbackOnly && canEdit(ic, s))
        return deliverOnce(ic, s, key, wait, explicitEcho, true, retryFallback, false);
    return handled;
}

bool Addon::deliverOnce(InputContext& ic, Context& s, HeldKey key, bool* wait, bool explicitEcho,
                        [[maybe_unused]] bool fallbackOnly, bool& retryFallback,
                        bool allowPassthrough) {
    retryFallback = false;
    if (s.applying) {
        return false;
    }
    auto f = frame(ic, s, explicitEcho);
#if TD_WITH_DIRECT
#if TD_WITH_EBPF
    markDaemonAvailability(f, s);
#endif
#if TD_WITH_UINPUT
    if ((f.flags & TD_FOCUS) && requestedMode(&ic) == Mode::Uinput &&
        !uinputAvailable(static_cast<uint8_t>(td_codec(engine_.get(), &f))))
        f.flags |= TD_DAEMON_UNAVAILABLE;
#endif
    if (fallbackOnly)
        f.flags |= TD_DAEMON_UNAVAILABLE | TD_FALLBACK_REPLAY;
    const auto origin = static_cast<Lane>(td_lane(engine_.get(), s.policy.get(), &f));
#endif
    TdPlan p;
#if TD_WITH_DIRECT
    // Checkpoint before stepping: if the plan turns out to be for a direct
    // lane but cannot be sent there, deliver() replays this key through the
    // fallback lane. Restoring first makes the replay step the key exactly
    // once; without it the key is fed twice — and for doubled Telex keys
    // (oo/dd/aa) a second feed is repeat-to-undo, so they stay literal.
    std::unique_ptr<TdContext, decltype(&td_context_free)> checkpoint{
        fallbackOnly ? nullptr : td_context_clone(s.policy.get()), td_context_free};
    const auto restoreCheckpoint = [&] {
        if (checkpoint)
            td_context_restore(s.policy.get(), checkpoint.get());
    };
#endif
    const int stepRc = td_step_bridge(engine_.get(), s.policy.get(), &f, key.token, &p);
    if (stepRc == 0) {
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
        TD_ERROR("delivery: edit plan exceeds frontend buffer bounds");
        clear(ic, s);
        return false;
    }
#if TD_WITH_EBPF
    // Queued keys were already accepted from the frontend; deliver them
    // through the daemon FIFO rather than passing them back through a
    // different channel. Convert an unchanged delimiter plan into a literal
    // commit for that lane.
    if (!allowPassthrough && p.from_ebpf && key.token >= 32 && key.token <= 126 &&
        !p.consume && !p.erase && !p.erase_after && !p.commit_len && !p.preedit_len &&
        !p.surrounding_edit && requestedMode(&ic) == Mode::Ebpf) {
        p.commit[0] = static_cast<char>(key.token);
        p.commit_len = 1;
        p.consume = 1;
    }
    // Ownership-first eBPF lane: an identity literal (the key inserts exactly
    // the character the physical key already produces, with no erase/edit)
    // needs no forged event. Do not accept the key so the compositor delivers
    // the user's physical key exactly once, but arm a policy echo barrier:
    // until the app snapshot contains that literal, subsequent keys wait
    // instead of erasing/inserting against stale surrounding text.
    if (allowPassthrough && p.from_ebpf && ic.frontendName() == "ibus" &&
        origin == Lane::Ebpf && requestedMode(&ic) == Mode::Ebpf && !fallbackOnly &&
        s.ebpfRequestId == 0 && s.heldKeys.empty() && !s.applying && !p.surrounding_edit &&
        !p.erase && !p.erase_after && !p.replace_selection && !p.preedit_len &&
        !p.wait_snapshot && p.commit_len == 1 && key.token >= 32 && key.token <= 126 &&
        static_cast<unsigned char>(p.commit[0]) == key.token &&
        td_arm_literal_echo(s.policy.get(), &f, key.token)) {
        s.ebpfLastInjectionNs = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch())
                .count());
        return false;
    }
#endif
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
    s.applying = true;
#if TD_WITH_EBPF
    const auto lane = static_cast<Lane>(td_lane(engine_.get(), s.policy.get(), &f));
    // Official Preedit/Surrounding plans stay in Fcitx, including a final
    // Surrounding echo that arrives after the daemon becomes available.
    if (p.from_ebpf) {
        if (origin == Lane::Ebpf && lane == Lane::Ebpf && requestedMode(&ic) == Mode::Ebpf &&
            !p.surrounding_edit && !p.erase_after && !p.preedit_len) {
            key.awaitingEbpf = true;
            if (const auto result = applyEbpf(ic, s, p, key, checkpoint.get());
                result.has_value())
                return *result;
        }
        if (!fallbackOnly) {
            restoreCheckpoint();
            retryFallback = true;
            return false;
        }
        clear(ic, s);
        return false;
    }
#endif
#if TD_WITH_UINPUT
    if (p.from_uinput) {
        if (origin == Lane::Uinput && requestedMode(&ic) == Mode::Uinput && !p.surrounding_edit &&
            !p.erase_after && !p.preedit_len) {
            if (const auto result = applyUinput(ic, s, p, key); result.has_value())
                return *result;
        }
        if (!fallbackOnly) {
            restoreCheckpoint();
            retryFallback = true;
            return false;
        }
        clear(ic, s);
        return false;
    }
#endif
    const bool replacesText = p.surrounding_edit || p.erase || p.erase_after || p.replace_selection;
    const auto completionApp =
        p.replace_selection && p.wait_snapshot ? std::optional{copy(f.app)} : std::nullopt;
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

#if TD_WITH_UINPUT
bool Addon::uinputAvailable(uint8_t codec) {
    if (!uinput_)
        uinput_ = std::make_unique<td::uinput::Client>(instance_->eventLoop(),
                                                       [this] { updateAllModeActions(); });
    return uinput_->available(static_cast<td::Codec>(codec));
}

std::optional<bool> Addon::applyUinput(InputContext& ic, Context& s, const TdPlan& plan,
                                       HeldKey key) {
    if (key.token == TD_FLUSH) {
        clear(ic, s);
        return false;
    }
    if (!plan.erase && !plan.commit_len)
        return plan.consume != 0;
    if (key.raw &&
        key.raw->states().testAny(KeyStates{KeyState::Ctrl, KeyState::Alt, KeyState::Super,
                                            KeyState::CapsLock, KeyState::Hyper, KeyState::Mod5}))
        return std::nullopt;
    const bool shift = key.raw && key.raw->states().test(KeyState::Shift);
    const auto f = frame(ic, s);
    const auto codec = static_cast<td::Codec>(td_codec(engine_.get(), &f));
    // Unlike eBPF, uinput re-enters the same seat. Re-emitting an unchanged
    // key can collide with the original press while it is still held.
    if (key.raw && plan.consume && !plan.erase && plan.commit_len == 1 && key.token >= 32 &&
        key.token <= 126 && static_cast<unsigned char>(plan.commit[0]) == key.token &&
        Key::keySymToUnicode(key.raw->sym()) == key.token &&
        uinput_->matchesPhysicalPress(static_cast<char32_t>(key.token), key.raw->code(), shift,
                                      codec))
        return false;
    if (shift)
        return std::nullopt;
    const auto text = td::frontend::planText(plan);
    if (plan.commit_len && text.empty())
        return std::nullopt;
    std::vector<uint16_t> echo;
    const auto result = uinput_->submit(plan.erase, text, echo, codec);
    if (result == td::uinput::Result::Rejected)
        return std::nullopt;
    if (result == td::uinput::Result::Uncertain) {
        clear(ic, s);
        return plan.consume != 0;
    }
    if (s.uinputEcho.size() + echo.size() > td::uinput::maxErase + td::uinput::maxKeys)
        s.uinputEcho.clear();
    s.uinputEcho.insert(s.uinputEcho.end(), echo.begin(), echo.end());
    s.uinputEchoUntilNs =
        static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                  std::chrono::steady_clock::now().time_since_epoch())
                                  .count()) +
        250000000;
    return plan.consume != 0;
}
#endif

#if TD_WITH_EBPF
std::optional<bool> Addon::applyEbpf(InputContext& ic, Context& s, const TdPlan& p, HeldKey key,
                                    const TdContext* checkpoint) {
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
    auto& transport = td::frontend::EbpfTransport::instance();
    const auto text = td::frontend::planText(p);
    if (p.commit_len && text.empty())
        return std::nullopt;
    const uint64_t focusGeneration = transport.focusGeneration();
    const uint64_t requestId = transport.nextRequestId();
    s.ebpfRequestId = requestId;
    s.ebpfLastInjectionNs =
        static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                  std::chrono::steady_clock::now().time_since_epoch())
                                  .count());
    s.ebpfEcho.clear();
    // Keep the pre-plan context with the in-flight request: if the daemon
    // rejects before sending, the completion callback restores it so the
    // fallback replay steps this key exactly once (see deliverOnce).
    s.ebpfCheckpoint.reset(td_context_clone(checkpoint));
    s.ebpfCheckpointRequestId = requestId;
    // Only frontends that route synthetic keys back through Fcitx can echo.
    // Native Wayland text-input and the GNOME Shell IBus bridge (frontend
    // "ibus") never return our injected wl_keyboard events, so tracking
    // tokens there only risks swallowing the user's next physical press.
    if (ic.frontendName() != "wayland_v2" && ic.frontendName() != "ibus") {
        for (uint32_t i = 0; i < p.erase; ++i)
            s.ebpfEcho.emplace_back(8U, s.ebpfLastInjectionNs);
        for (const auto ch : text)
            s.ebpfEcho.emplace_back(static_cast<uint32_t>(ch), s.ebpfLastInjectionNs);
    }
    auto icRef = ic.watch();
    const bool consumed = p.consume != 0;
    const bool started = transport.submit(
        requestId, p.erase, std::move(text),
        [this, icRef, requestId, key, consumed, focusGeneration](int result) {
            if (shuttingDown_.load(std::memory_order_acquire)) {
                return;
            }
            ebpfDispatcher_.schedule([this, icRef, requestId, result, key, consumed,
                                      focusGeneration] {
                if (!icRef.isValid()) {
                    return;
                }
                auto* ic = icRef.get();
                auto& s = *ic->propertyFor(&factory_);
                if (s.ebpfRequestId != requestId) {
                    return;
                }
                s.ebpfRequestId = 0;
                auto checkpoint = std::move(s.ebpfCheckpoint);
                const bool checkpointValid =
                    s.ebpfCheckpointRequestId == requestId && checkpoint != nullptr;
                s.ebpfCheckpointRequestId = 0;
                if (result != 0) {
                    s.ebpfEcho.clear();
                    TD_WARN("delivery: daemon edit failed (id="
                            << requestId << ", status=" << result << "); using the fallback lane");
                    // The daemon cannot edit this focus epoch. A transient
                    // preflight rejection (-ENOTCONN, no verified focus target)
                    // sent nothing and the observer can recover on the next
                    // focus event/key; only pause eBPF briefly instead of
                    // latching Preedit for the rest of the focus epoch.
                    // Other failures keep the existing epoch fallback.
                    const bool transient = result == -ENOTCONN;
                    if (transient) {
                        const uint64_t nowNs = static_cast<uint64_t>(
                            std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::steady_clock::now().time_since_epoch())
                                .count());
                        s.ebpfRetryAfterNs = nowNs + 50000000ULL;
                    } else {
                        s.ebpfFailedFocusGen = focusGeneration;
                    }
                    if (!canEdit(*ic, s)) {
                        discardHeld(s);
                        return;
                    }
                    // Only preflight rejection guarantees no event was sent.
                    // An unconsumed key already passed through the frontend.
                    if (!consumed ||
                        (result != -EAGAIN && result != -EINVAL && result != -ENOTCONN)) {
                        settleHeldLiteral(*ic, s);
                        clear(*ic, s);
                        updateLane(*ic, s, true);
                        return;
                    }
                    // Nothing was sent for this key, so the pre-plan context
                    // is still exact: restore it and let the fallback replay
                    // step the key once instead of a second time.
                    if (checkpointValid)
                        td_context_restore(s.policy.get(), checkpoint.get());
                    TD_DEBUG("delivery: fallback replay from pre-plan checkpoint (id="
                             << requestId << ")");
                    bool wait = false;
                    const bool handled =
                        deliver(*ic, s, key.token, &wait, false, key.raw, key.time, true);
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
                s.ebpfRetryAfterNs = 0;
                if (s.enabled && ic->hasFocus()) {
                    drainKeys(*ic, s);
                    updateLane(*ic, s);
                }
            });
        },
        focusGeneration);
    if (!started) {
        TD_WARN("delivery: daemon did not accept the edit request");
        s.ebpfRequestId = 0;
        s.ebpfCheckpoint.reset();
        s.ebpfCheckpointRequestId = 0;
        s.ebpfEcho.clear();
        s.ebpfFailedFocusGen = focusGeneration;
        return std::nullopt;
    }
    return consumed;
}
#endif

} // namespace td::frontend
