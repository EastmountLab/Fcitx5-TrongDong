/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "policy/runtime.hpp"
#include <deque>
#include <fcitx-utils/event.h>
#include <fcitx-utils/key.h>
#include <fcitx/inputcontextproperty.h>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace td::frontend {
using fcitx::EventSource;
using fcitx::EventSourceTime;
using fcitx::InputContextProperty;

enum class Lane {
    Preedit,
    Surrounding,
#if TD_WITH_EBPF
    Ebpf,
#endif
#if TD_WITH_UINPUT
    Uinput,
#endif
    Passthrough
};
struct HeldKey {
    uint32_t token;
    std::optional<fcitx::Key> raw;
    int time = 0;
    bool awaitingEbpf = false;
};

struct Context final : InputContextProperty {
    ~Context() override;
    std::unique_ptr<TdContext, decltype(&td_context_free)> policy{td_context_new(),
                                                                  td_context_free};
    bool enabled = false;
    bool applying = false;
    bool observedWhileApplying = false;
    bool hasSuggestions = false;
#if TD_WITH_UINPUT
    std::deque<uint16_t> uinputEcho;
    uint64_t uinputEchoUntilNs = 0;
#endif
    bool consumedRestoreEscape = false;
    std::string candidateSuggestions;
    uint64_t suggestionRevision = 0;
    uint64_t surroundingRevision = 0;
#if TD_WITH_EBPF
    uint64_t ebpfRequestId = 0;
    // Pre-plan policy snapshot of the in-flight eBPF request, restored if the
    // daemon rejects before sending so the fallback replay steps the key once.
    std::unique_ptr<TdContext, decltype(&td_context_free)> ebpfCheckpoint{nullptr, td_context_free};
    uint64_t ebpfCheckpointRequestId = 0;
    uint64_t ebpfLastInjectionNs = 0;
    // Focus epoch for which the daemon could not complete an edit; the
    // configured fallback lane is used until the focus changes.
    uint64_t ebpfFailedFocusGen = 0;
    // Short retry window after a transient preflight rejection (the daemon
    // had no verified focus target). Do not poison the whole focus epoch:
    // retry the eBPF lane once this monotonic deadline passes.
    uint64_t ebpfRetryAfterNs = 0;
    // (token, injection time ns) of synthetic keys the daemon is about to
    // emit. Entries expire quickly: clients that insert synthetic keys
    // directly (GTK Wayland, Chromium web fields) never echo them back
    // through the IM, and a stale entry would swallow the user's next
    // identical physical press — exactly the doubled-key (oo/dd/aa) case.
    std::deque<std::pair<uint32_t, uint64_t>> ebpfEcho;
#endif
    std::unique_ptr<EventSourceTime> echoTimeout;
    std::unique_ptr<EventSource> echoDispatch;
    bool explicitEcho = false;
    std::vector<HeldKey> heldKeys;
    std::optional<std::string> completionWaitApp;
    std::string heldProgram;
#if TD_WITH_EBPF
    mutable std::string observedAppId;
#endif
    bool draining = false;
    std::optional<Lane> shownLane;
};

TdFrame frame(const fcitx::InputContext&, bool explicitEcho = false);
TdFrame frame(const fcitx::InputContext&, const Context&, bool explicitEcho = false);
std::string copy(TdBytes);
bool canEdit(const fcitx::InputContext&, const Context&);

} // namespace td::frontend
