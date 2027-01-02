/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "addon.hpp"
#if TD_WITH_EBPF
#include "ebpf/client.hpp"
#endif
#include <fcitx/inputcontext.h>
#include <fcitx/inputcontextmanager.h>
#include <fcitx/instance.h>
#include <fcitx/userinterfacemanager.h>
#include <chrono>

namespace td::frontend {
using namespace fcitx;

namespace {
constexpr auto modeNames = std::to_array<const char*>({
    "Preedit",
    "Surrounding",
#if TD_WITH_EBPF
    "eBPF",
#endif
#if TD_WITH_UINPUT
    "uinput",
#endif
});
const char* modeName(Mode mode) {
    const auto index = static_cast<size_t>(mode);
    return index < modeNames.size() ? modeNames[index] : "Unknown";
}
const char* laneName(Lane lane) {
    switch (lane) {
    case Lane::Preedit:
        return "Preedit";
    case Lane::Surrounding:
        return "Surrounding";
#if TD_WITH_EBPF
    case Lane::Ebpf:
        return "eBPF";
#endif
#if TD_WITH_UINPUT
    case Lane::Uinput:
        return "uinput";
#endif
    case Lane::Passthrough:
        return "Pass-through";
    }
    return "Pass-through";
}
} // namespace

using config::OutputCodec;
Mode Addon::requestedMode(InputContext* ic) {
    if (!ic) {
        return *settings_.output->mode;
    }
    auto f = frame(*ic, *ic->propertyFor(&factory_));
    return static_cast<Mode>(td_mode(engine_.get(), ic->propertyFor(&factory_)->policy.get(), &f));
}

#if TD_WITH_EBPF
void Addon::markDaemonAvailability(TdFrame& frame, const Context& s) {
    if (!(frame.flags & TD_FOCUS) ||
        static_cast<Mode>(td_mode(engine_.get(), s.policy.get(), &frame)) != Mode::Ebpf)
        return;
    auto& client = td::EbpfClient::instance();
    const uint64_t focusGen = client.focusGeneration();
    const uint64_t nowNs = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
    // The daemon is unusable for this focus epoch when it is disconnected,
    // has no focused client socket yet, or failed an edit for this epoch.
    // A transient preflight rejection only pauses eBPF until its short retry
    // deadline so one missed focus event cannot force Preedit for all words.
    if (!client.available() || focusGen == 0U ||
        (s.ebpfFailedFocusGen != 0U && s.ebpfFailedFocusGen == focusGen) ||
        (s.ebpfRetryAfterNs != 0U && nowNs < s.ebpfRetryAfterNs))
        frame.flags |= TD_DAEMON_UNAVAILABLE;
}
#endif

Lane Addon::effectiveLane(InputContext* ic) {
    if (!ic)
        return Lane::Passthrough;
    auto& s = *ic->propertyFor(&factory_);
    auto f = frame(*ic, s);
#if TD_WITH_EBPF
    markDaemonAvailability(f, s);
#endif
#if TD_WITH_UINPUT
    if ((f.flags & TD_FOCUS) && requestedMode(ic) == Mode::Uinput &&
        !uinputAvailable(static_cast<uint8_t>(td_codec(engine_.get(), &f))))
        f.flags |= TD_DAEMON_UNAVAILABLE;
#endif
    return static_cast<Lane>(td_lane(engine_.get(), s.policy.get(), &f));
}

void Addon::updateLane(InputContext& ic, Context& s, bool force) {
    if (!s.enabled || !ic.hasFocus()) {
        return;
    }
    const auto lane = effectiveLane(&ic);
    if (force || !s.shownLane || *s.shownLane != lane) {
        s.shownLane = lane;
        modeAction_.update(&ic);
    }
}

void Addon::updateAllModeActions() {
    instance_->inputContextManager().foreachFocused([this](InputContext* ic) {
        auto& s = *ic->propertyFor(&factory_);
        if (s.enabled) {
            for (auto& choice : choices_) {
                choice.update(ic);
            }
            updateLane(*ic, s, true);
            updateMapActions(*ic);
            updatePreferenceActions(*ic);
            syncMenuActions(*ic, true);
            codecAction_.update(ic);
            for (auto& choice : codecChoices_)
                choice.update(ic);
        }
        return true;
    });
}

bool Addon::setMode(InputContext* ic, uint8_t mode) {
    if (!ic || !ic->hasFocus()) {
        return false;
    }
    auto& s = *ic->propertyFor(&factory_);
    if (!s.enabled || s.applying) {
        return false;
    }
#if TD_WITH_EBPF
    const auto previous = requestedMode(ic);
    if (s.ebpfRequestId == 0)
#endif
        settleHeldLiteral(*ic, s);
    auto f = frame(*ic, *ic->propertyFor(&factory_));
    if (!td_choose_mode(engine_.get(), s.policy.get(), &f, mode)) {
        return false;
    }
#if TD_WITH_EBPF
    const auto requested = requestedMode(ic);
    if (requested != previous && (s.ebpfRequestId != 0 || previous == Mode::Ebpf)) {
        const auto lane = static_cast<Lane>(td_lane(engine_.get(), s.policy.get(), &f));
        if (s.ebpfRequestId != 0 || lane == Lane::Ebpf) {
            settleHeldLiteral(*ic, s);
            cancelEbpf(s);
            clear(*ic, s);
        }
    }
#endif
    const TdFrame global{};
#if TD_WITH_UINPUT
    s.uinputEcho.clear();
    if (requestedMode(ic) == Mode::Uinput)
        uinputAvailable(requestedCodec(ic));
#endif
    settings_.output.mutableValue()->mode.setValue(
        static_cast<Mode>(td_mode(engine_.get(), nullptr, &global)));
#if TD_WITH_EBPF
    updateEbpfPolicy();
    syncEbpf();
#endif
    persistSettings();
    updateAllModeActions();
    return true;
}

uint8_t Addon::requestedCodec(InputContext* ic) const {
    const auto f = ic ? frame(*ic) : TdFrame{};
    return td_codec(engine_.get(), &f);
}

void Addon::setCodec(InputContext* ic, uint8_t value) {
    if (!ic || !ic->hasFocus())
        return;
    const auto& context = *ic->propertyFor(&factory_);
    if (!context.enabled || context.applying)
        return;
    const auto f = frame(*ic, *ic->propertyFor(&factory_));
    if (!td_choose_codec(engine_.get(), &f, value))
        return;
    settings_.output.mutableValue()->codec.setValue(
        static_cast<OutputCodec>(requestedCodec(nullptr)));
#if TD_WITH_EBPF
    updateEbpfPolicy();
#endif
    persistSettings();
    updateAllModeActions();
}

void Addon::setupCodecActions() {
    auto& ui = instance_->userInterfaceManager();
    codecAction_.setMenu(&codecMenu_);
    codecAction_.iconName = "character-set";
    codecAction_.text = [this](InputContext* ic) {
        return label("Encoding: ") + label(td::codecNames[requestedCodec(ic)]);
    };
    ui.registerAction("trongdong-codec", &codecAction_);
    constexpr std::array<const char*, td::codecNames.size() + 1> ids{
        "trongdong-codec-unicode",       "trongdong-codec-tcvn3",
        "trongdong-codec-vni",           "trongdong-codec-nfd",
        "trongdong-codec-viqr",          "trongdong-codec-viscii",
        "trongdong-codec-windows1258",   "trongdong-codec-vps",
        "trongdong-codec-bkhcm1",        "trongdong-codec-bkhcm2",
        "trongdong-codec-vietware-full", "trongdong-codec-vietware-x",
        "trongdong-codec-ncr-decimal",   "trongdong-codec-ncr-hex",
        "trongdong-codec-c-unicode",     "trongdong-codec-c-octal",
        "trongdong-codec-global",
    };
    for (size_t i = 0; i < codecChoices_.size(); ++i) {
        auto& choice = codecChoices_[i];
        choice.iconName = i < td::codecNames.size() ? codecAction_.iconName : defaultMenuIcon;
        if (i < td::codecNames.size()) {
            choice.setCheckable(true);
            choice.text = [this, i](InputContext*) { return label(td::codecNames[i]); };
            choice.checked = [this, i](InputContext* ic) { return requestedCodec(ic) == i; };
        } else {
            choice.text = [this](InputContext*) {
                return label("Use global encoding for this app");
            };
        }
        choice.click = [this, i](InputContext* ic) { setCodec(ic, static_cast<uint8_t>(i)); };
        ui.registerAction(ids[i], &choice);
        codecMenu_.addAction(&choice);
    }
}

void Addon::setupModeActions() {
    auto& ui = instance_->userInterfaceManager();
    modeAction_.setMenu(&modeMenu_);
    modeAction_.iconName = "document-edit";
    modeAction_.text = [this](InputContext* ic) {
        const auto requested = label(modeName(requestedMode(ic)));
        const auto lane = effectiveLane(ic);
        const auto effective = label(laneName(lane));
        if (lane == Lane::Passthrough) {
            return label("Mode: ") + requested + label(" (unavailable)");
        }
        return requested == effective ? label("Mode: ") + requested
                                      : label("Mode: ") + requested + " → " + effective;
    };
    modeAction_.detail = [this](InputContext* ic) {
        return label("Requested: ") + label(modeName(requestedMode(ic))) + label("; current: ") +
               label(laneName(effectiveLane(ic)));
    };
    ui.registerAction("trongdong-mode", &modeAction_);
    constexpr std::array<const char*, td::modes.size() + 1> names{
        "trongdong-mode-preedit", "trongdong-mode-surrounding",
#if TD_WITH_EBPF
        "trongdong-mode-ebpf",
#endif
#if TD_WITH_UINPUT
        "trongdong-mode-uinput",
#endif
        "trongdong-mode-global",
    };
    constexpr std::array<const char*, td::modes.size() + 1> icons{
        menuIcon("format-text-underline", "character-set"),
        menuIcon("edit-find-replace", "edit-find"),
#if TD_WITH_EBPF
        "system-run",
#endif
#if TD_WITH_UINPUT
        "input-keyboard",
#endif
        defaultMenuIcon,
    };
    for (size_t i = 0; i < choices_.size(); ++i) {
        auto& choice = choices_[i];
        choice.iconName = icons[i];
        if (i == names.size() - 1) {
            choice.text = [this](InputContext*) { return label("Use global mode for this app"); };
            choice.click = [this](InputContext* ic) { setMode(ic, TD_MODE_INHERIT); };
            ui.registerAction(names[i], &choice);
            modeMenu_.addAction(&choice);
            continue;
        }
        const auto mode = static_cast<Mode>(i);
        choice.setCheckable(true);
        choice.text = [this, mode](InputContext*) { return label(modeName(mode)); };
        choice.checked = [this, mode](InputContext* ic) { return requestedMode(ic) == mode; };
        choice.click = [this, mode](InputContext* ic) { setMode(ic, static_cast<uint8_t>(mode)); };
        ui.registerAction(names[i], &choice);
        modeMenu_.addAction(&choice);
    }
}

} // namespace td::frontend
