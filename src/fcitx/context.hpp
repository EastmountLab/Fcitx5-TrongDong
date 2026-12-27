/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "policy/runtime.hpp"
#include <fcitx-utils/event.h>
#include <fcitx-utils/key.h>
#include <fcitx/inputcontextproperty.h>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace td::frontend {
using fcitx::EventSource;
using fcitx::EventSourceTime;
using fcitx::InputContextProperty;

#if TD_WITH_EBPF
enum class Lane { Preedit, Surrounding, Ebpf, Passthrough };
#else
enum class Lane { Preedit, Surrounding, Passthrough };
#endif
struct Context final : InputContextProperty {
    ~Context() override;
    std::unique_ptr<TdContext, decltype(&td_context_free)> policy{td_context_new(),
                                                                  td_context_free};
    bool enabled = false;
    bool applying = false;
    bool observedWhileApplying = false;
    bool hasSuggestions = false;
    bool consumedRestoreEscape = false;
    std::string candidateSuggestions;
    uint64_t suggestionRevision = 0;
    uint64_t surroundingRevision = 0;
#if TD_WITH_EBPF
    uint64_t ebpfRequestId = 0;
    uint64_t ebpfLastInjectionNs = 0;
    // Focus epoch for which the daemon could not complete an edit; the
    // configured fallback lane is used until the focus changes.
    uint64_t ebpfFailedFocusGen = 0;
    // Raw key of the edit currently in flight, so a failed edit can be
    // forwarded to the application instead of being dropped.
    fcitx::Key ebpfRawKey;
    std::deque<uint32_t> ebpfEcho;
#endif
    std::unique_ptr<EventSourceTime> echoTimeout;
    std::unique_ptr<EventSource> echoDispatch;
    bool explicitEcho = false;
    std::vector<uint32_t> heldKeys;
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
