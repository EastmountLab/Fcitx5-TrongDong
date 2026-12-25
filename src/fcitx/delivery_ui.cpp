/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "addon.hpp"
#include "log.hpp"
#include <fcitx/candidatelist.h>
#include <fcitx/inputcontext.h>
#include <functional>
#include <fcitx/inputpanel.h>
#include <string_view>

namespace td::frontend {
using namespace fcitx;

void Addon::setPreedit(InputContext& ic, std::string_view shown) {
    if (ic.inputPanel().clientPreedit().toString() == shown) {
        return;
    }
    Text t;
    t.append(std::string(shown));
    t.setCursor(static_cast<int>(shown.size()));
    ic.inputPanel().setClientPreedit(t);
    ic.updatePreedit();
}

namespace {
class SuggestionCandidate final : public CandidateWord {
public:
    using Select = std::function<void(InputContext*)>;

    SuggestionCandidate(std::string_view word, Select select)
        : CandidateWord(Text(std::string(word))), select_(std::move(select)) {}

    void select(InputContext* ic) const override {
        // Selection may synchronously replace this list.
        const auto invoke = select_;
        invoke(ic);
    }

private:
    Select select_;
};
} // namespace

void Addon::setSuggestions(InputContext& ic, Context& s, std::string_view shown) {
    if (ic.frontendName() == "androidfrontend") {
        auto& panel = ic.inputPanel();
        if (s.candidateSuggestions == shown && (shown.empty() || panel.candidateList()))
            return;
        s.candidateSuggestions = shown;
        s.hasSuggestions = !shown.empty();
        const auto revision = ++s.suggestionRevision;
        if (shown.empty()) {
            panel.setCandidateList(nullptr);
        } else {
            auto list = std::make_unique<CommonCandidateList>();
            list->setPageSize(3);
            list->setLayoutHint(CandidateLayoutHint::Horizontal);
            uint32_t index = 0;
            while (!shown.empty() && index < 3) {
                const auto end = shown.find('\n');
                const auto token = TD_SUGGEST_1 + index++;
                list->append<SuggestionCandidate>(shown.substr(0, end),
                    [this, owner = ic.watch(), revision, token](InputContext* target) {
                        if (!target || !owner.isValid() || owner.get() != target)
                            return;
                        auto& state = *target->propertyFor(&factory_);
                        if (!canEdit(*target, state) || !state.hasSuggestions ||
                            state.suggestionRevision != revision || !state.heldKeys.empty())
                            return;
                        deliver(*target, state, token);
                        updateLane(*target, state);
                    });
                if (end == std::string_view::npos)
                    break;
                shown.remove_prefix(end + 1);
            }
            panel.setCandidateList(std::move(list));
        }
        ic.updateUserInterface(UserInterfaceComponent::InputPanel);
        return;
    }
    std::string formatted;
    unsigned i = 0;
    while (!shown.empty() && i < 3) {
        const auto end = shown.find('\n');
        if (i) {
            formatted += "   ";
        }
        formatted += std::to_string(++i) + ". ";
        formatted += shown.substr(0, end);
        if (end == std::string_view::npos) {
            break;
        }
        shown.remove_prefix(end + 1);
    }
    if (ic.inputPanel().auxDown().toString() != formatted) {
        Text t;
        t.append(formatted);
        ic.inputPanel().setAuxDown(t);
        ic.updateUserInterface(UserInterfaceComponent::InputPanel);
    }
    s.hasSuggestions = !formatted.empty();
}

void Addon::clear(InputContext& ic, Context& s) {
    TD_DEBUG("addon clear program=" + ic.program());
    discardHeld(s);
#if TD_WITH_EBPF
    s.ebpfEcho.clear();
#endif
    td_context_reset(s.policy.get());
    setPreedit(ic, {});
    setSuggestions(ic, s, {});
}

bool Addon::commitFcitx(InputContext& ic, Context& s, const TdPlan& p, bool clearPreedit,
                        bool withCursor) {
    if (!canEdit(ic, s)) {
        clear(ic, s);
        return false;
    }
    if (clearPreedit)
        setPreedit(ic, {});
    if (!canEdit(ic, s)) {
        clear(ic, s);
        return false;
    }
    const std::string text(p.commit, p.commit_len);
    if (withCursor)
        ic.commitStringWithCursor(text, p.commit_cursor);
    else
        ic.commitString(text);
    return true;
}

bool Addon::finishFcitxPlan(InputContext& ic, Context& s, const TdPlan& p, bool changed) {
    if (!canEdit(ic, s)) {
        clear(ic, s);
        return changed;
    }
    setPreedit(ic, std::string_view(p.preedit, p.preedit_len));
    if (canEdit(ic, s))
        setSuggestions(ic, s, std::string_view(p.suggestions, p.suggestions_len));
    return p.consume;
}
} // namespace td::frontend
