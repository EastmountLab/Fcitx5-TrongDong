/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "addon.hpp"
#include "log.hpp"
#include "policy/snapshot.hpp"
#include "policy/state.hpp"
#include <algorithm>
#include <fcitx-utils/key.h>
#include <fcitx/inputcontext.h>
#include <fcitx/instance.h>
#include <utility>

namespace td::frontend {
using namespace fcitx;

void Addon::discardHeld(Context& s) {
    s.heldKeys.clear();
    s.heldProgram.clear();
    s.completionWaitApp.reset();
    if (s.echoTimeout) {
        s.echoTimeout->setEnabled(false);
    }
    if (s.echoDispatch) {
        s.echoDispatch->setEnabled(false);
    }
    s.explicitEcho = false;
}

void Addon::dispatchAfterFrontendUpdate(InputContext& ic, Context& s, bool reportedText) {
    s.explicitEcho |= reportedText;
    if (!s.echoDispatch) {
        s.echoDispatch = instance_->eventLoop().addDeferEvent([this, &ic, &s](EventSource*) {
            // A Wayland surrounding event may precede the frontend's
            // done/serial update. Run outside that protocol callback,
            // with no fixed delay. For GTK, a just-reported snapshot is
            // useful even before the capability bit toggles back on.
            const bool reported = std::exchange(s.explicitEcho, false);
            drainKeys(ic, s, reported);
            updateLane(ic, s);
            return true;
        });
    }
    s.echoDispatch->setOneShot();
}

bool Addon::mayUseHeld(const InputContext& ic, const Context& s) const {
    return canEdit(ic, s) && ic.program() == s.heldProgram;
}

void Addon::settleHeldLiteral(InputContext& ic, Context& s) {
    if (s.heldKeys.empty()) {
        return;
    }
    const auto current = frame(ic, s);
    // If autocomplete rejects the empty commit or selects a different
    // suggestion, no surrounding deletion was authorized. Give this same
    // focused application the original keys so it owns the selection.
    const bool completion =
        s.completionWaitApp && mayUseHeld(ic, s) && *s.completionWaitApp == copy(current.app);
#if TD_WITH_EBPF
    const bool directWaiting = s.policy && s.policy->lane && td::isDirect(*s.policy->lane) &&
        td_echo_state(engine_.get(), s.policy.get(), &current) == TdEchoState::Waiting;
    const bool ebpf =
        s.ebpfRequestId != 0 ||
        std::any_of(s.heldKeys.begin(), s.heldKeys.end(),
                    [](const HeldKey& key) { return key.awaitingEbpf; }) ||
        directWaiting;
#endif
    const bool same = mayUseHeld(ic, s) && td_echo_state(engine_.get(), s.policy.get(), &current) !=
                                               TdEchoState::Conflict;
    auto pending = std::move(s.heldKeys);
    const auto program = s.heldProgram;
#if TD_WITH_EBPF
    cancelEbpf(s);
#endif
    const auto completionApp = s.completionWaitApp;
    clear(ic, s);
    if (completion) {
        for (const auto& key : pending) {
            if (!canEdit(ic, s) || ic.program() != program ||
                *completionApp != copy(frame(ic, s).app))
                break;
            if (key.raw)
                ic.forwardKey(*key.raw, false, key.time);
        }
        return;
    }
#if TD_WITH_EBPF
    if (ebpf) {
        for (const auto& key : pending) {
            if (!canEdit(ic, s) || ic.program() != program)
                break;
            if (key.raw)
                ic.forwardKey(*key.raw, false, key.time);
        }
        return;
    }
#endif
    if (same && canEdit(ic, s) && ic.program() == program) {
        // On timeout, flush buffered input as literal text.
        std::string literal;
        for (const auto& key : pending) {
            const auto ch = key.token;
            if (ch == '\b') {
                if (!literal.empty()) {
                    literal.pop_back();
                }
            } else if (ch >= 32 && ch <= 126) {
                literal.push_back(static_cast<char>(ch));
            }
        }
        if (!literal.empty()) {
            ic.commitString(literal);
        }
    }
}

void Addon::armEchoTimeout(InputContext& ic, Context& s) {
    constexpr uint64_t noReply = 120000;
    const auto deadline = fcitx::now(CLOCK_MONOTONIC) + noReply;
    if (!s.echoTimeout) {
        s.echoTimeout = instance_->eventLoop().addTimeEvent(
            CLOCK_MONOTONIC, deadline, 1000, [this, &ic, &s](EventSourceTime*, uint64_t) {
#if TD_WITH_EBPF
                if (s.ebpfRequestId != 0) {
                    // The daemon owns the request deadline; keep the buffered
                    // keys alive until its completion callback arrives.
                    if (!s.heldKeys.empty()) {
                        armEchoTimeout(ic, s);
                    }
                    return true;
                }
#endif
                drainKeys(ic, s);
                if (!s.heldKeys.empty()) {
                    TD_WARN("surrounding: snapshot confirmation timed out");
                    settleHeldLiteral(ic, s);
                    updateLane(ic, s);
                }
                return true;
            });
    } else {
        s.echoTimeout->setTime(deadline);
    }
    s.echoTimeout->setOneShot();
}

void Addon::enqueue(InputContext& ic, Context& s, HeldKey key, bool first) {
    constexpr size_t maxHeld = 128;
    if (s.heldKeys.size() == maxHeld) {
        TD_WARN("delivery: pending input queue reached its limit");
        if (first) {
            s.heldKeys.insert(s.heldKeys.begin(), std::move(key));
            settleHeldLiteral(ic, s);
            return;
        }
        settleHeldLiteral(ic, s);
    }
    if (s.heldKeys.empty()) {
        s.heldProgram = ic.program();
        armEchoTimeout(ic, s);
    }
    if (first)
        s.heldKeys.insert(s.heldKeys.begin(), std::move(key));
    else
        s.heldKeys.push_back(std::move(key));
}

void Addon::drainKeys(InputContext& ic, Context& s, bool explicitEcho) {
    if (s.draining || s.applying || s.heldKeys.empty()) {
        return;
    }
    if (!mayUseHeld(ic, s)) {
        discardHeld(s);
        return;
    }
    struct DrainGuard {
        Context& s;
        ~DrainGuard() { s.draining = false; }
    } guard{s};
    s.draining = true;
    bool progress = false;
    while (!s.heldKeys.empty() && mayUseHeld(ic, s)) {
#if TD_WITH_EBPF
        if (s.ebpfRequestId != 0) {
            return;
        }
#endif
        const auto current = frame(ic, s, explicitEcho);
        const auto echo = td_echo_state(engine_.get(), s.policy.get(), &current);
        if (echo == TdEchoState::Conflict) {
            TD_DEBUG("surrounding: discarded pending edit after conflicting snapshot");
            settleHeldLiteral(ic, s);
            return;
        }
        if (echo == TdEchoState::Ready)
            s.completionWaitApp.reset();
        bool wait = false;
        const auto key = s.heldKeys.front();
        const auto consumed =
            deliver(ic, s, key.token, &wait, explicitEcho, key.raw, key.time, false, false);
        if (wait) {
            if (progress) {
                armEchoTimeout(ic, s);
            }
            return;
        }
        if (s.heldKeys.empty() || !mayUseHeld(ic, s)) {
            break;
        }
        s.heldKeys.erase(s.heldKeys.begin());
#if TD_WITH_EBPF
        if (s.ebpfRequestId != 0) {
            return;
        }
#endif
        if (!consumed) {
            // Printable keys already consumed by the frontend cannot be
            // returned to its key handler. Preserve the original byte.
            if (key.awaitingEbpf && key.raw) {
                ic.forwardKey(*key.raw, false, key.time);
            } else if (key.token == 8 || key.token == TD_ESCAPE || key.token == TD_RAW_ESCAPE) {
                ic.forwardKey(Key(key.token == 8 ? FcitxKey_BackSpace : FcitxKey_Escape));
            } else {
                ic.commitString(std::string(1, static_cast<char>(key.token)));
            }
        }
        progress = true;
    }
    discardHeld(s);
}

} // namespace td::frontend
