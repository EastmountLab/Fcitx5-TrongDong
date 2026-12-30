/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "addon.hpp"
#include "log.hpp"
#include "policy/reopen.hpp"
#include "policy/state.hpp"
#include <algorithm>
#include <fcitx-utils/utf8.h>
#include <fcitx/inputcontext.h>

namespace td::frontend {

namespace {
bool canReplace(InputContext& ic, const Context& s, const TdFrame& original, const TdPlan& plan,
                bool explicitEcho) {
    const auto expected = copy(original.surrounding);
    const auto current = frame(ic, s, explicitEcho);
    if (plan.internal_surrounding)
        return canEdit(ic, s) && (plan.erase <= INT32_MAX);
    if (plan.replace_selection && (plan.erase || plan.erase_after)) {
        const auto begin = std::min(current.cursor, current.anchor);
        const auto end = std::max(current.cursor, current.anchor);
        if (!(current.flags & TD_DELETE_SELECTION) || plan.erase < current.cursor - begin ||
            plan.erase_after != end - current.cursor)
            return false;
    } else if (plan.erase_after && (!(current.flags & TD_COMMIT_CURSOR) ||
                                    fcitx::utf8::length(expected) <
                                        static_cast<size_t>(current.cursor) + plan.erase_after)) {
        return false;
    }
    return canEdit(ic, s) && (original.flags & TD_SURROUNDING) &&
           (current.flags & TD_SURROUNDING) && original.cursor == current.cursor &&
           original.anchor == current.anchor &&
           (plan.replace_selection ? original.cursor != original.anchor
                                   : original.cursor == original.anchor) &&
           original.surrounding_revision == current.surrounding_revision &&
           original.surrounding.len == current.surrounding.len &&
           expected == std::string_view(current.surrounding.data, current.surrounding.len) &&
           plan.erase <= current.cursor && plan.erase <= static_cast<uint32_t>(INT32_MAX);
}
} // namespace

bool Addon::applySurrounding(InputContext& ic, Context& s, const TdFrame& f, const TdPlan& p,
                             bool explicitEcho) {
    if (!canReplace(ic, s, f, p, explicitEcho)) {
        TD_DEBUG("surrounding: edit cancelled; context or snapshot no longer valid");
        clear(ic, s);
        return false;
    }
    const bool deleted = p.erase || p.erase_after;
    if (deleted)
        ic.deleteSurroundingText(-static_cast<int>(p.erase), p.erase + p.erase_after);
    if (!p.commit_len && !(p.replace_selection && !deleted))
        return finishFcitxPlan(ic, s, p, deleted);

    const bool withCursor = p.erase_after && !p.replace_selection;
    if (!commitFcitx(ic, s, p, !p.surrounding_edit && !p.erase, withCursor))
        return deleted;
    return finishFcitxPlan(ic, s, p, true);
}
bool Addon::androidReopenKey(InputContext* ic, uint32_t key) {
    if (!ic || ic->frontendName() != "androidfrontend")
        return false;
    const auto& s = *ic->propertyFor(&factory_);
    // A new explicit tap need not wait for an old Surrounding echo. The
    // host has already restricted this to that tap, and applying an edit
    // still requires an independently matched pair of snapshots. Do not
    // displace active preedit or keys actually queued for the old edit.
    return canEdit(*ic, s) && !s.applying && s.heldKeys.empty() &&
           s.policy->lane != td::Lane::Preedit && requestedMode(ic) == Mode::Surrounding &&
           td::isReopenKey(*engine_, key);
}

bool Addon::androidReopenEcho(InputContext* ic, const std::vector<uint32_t>& keys,
                              const std::string& original, uint32_t cursor) {
    if (keys.empty() || keys.size() > 16 || !androidReopenKey(ic, keys.front()))
        return false;
    auto& s = *ic->propertyFor(&factory_);
    const auto f = frame(*ic, s);
    const auto snap = td::snapshot(f);
    TdFrame before = f;
    before.surrounding = {original.data(), original.size()};
    before.cursor = before.anchor = cursor;
    const auto originalSnap = td::snapshot(before);
    if (!snap || !originalSnap)
        return false;
    TdContext next;
    next.app = td::application(f);
    next.codec = engine_->outputCodec(f);
    next.typing = engine_->typingFor(next.app);
    next.epoch = engine_->epoch;
    TdPlan plan{};
    if (!td::reopenEchoKeys(*engine_, next, *snap, *originalSnap, f.flags & TD_COMMIT_CURSOR, keys,
                            plan))
        return false;
    if (!plan.surrounding_edit)
        return plan.consume != 0;
    // Retire only the old ownership/echo, and only after the new edit
    // passed both snapshot checks. Never discard queued keystrokes here.
    td_context_reset(s.policy.get());
    s.applying = true;
    const auto applied = applySurrounding(*ic, s, f, plan, false);
    s.applying = false;
    if (s.observedWhileApplying && canEdit(*ic, s)) {
        const auto observed = frame(*ic, s);
        td_observe(engine_.get(), s.policy.get(), &observed);
    }
    s.observedWhileApplying = false;
    return applied;
}
} // namespace td::frontend
