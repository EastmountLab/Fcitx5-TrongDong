// SPDX-License-Identifier: GPL-3.0-or-later
#include "addon.hpp"
#include "log.hpp"
#include <algorithm>
#include <fcitx-utils/utf8.h>
#include <fcitx/inputcontext.h>

namespace td::frontend {

namespace {
bool canReplace(InputContext& ic, const Context& s, const TdFrame& original, const TdPlan& plan,
                bool explicitEcho) {
    const auto expected = copy(original.surrounding);
    const auto current = frame(ic, s, explicitEcho);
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
} // namespace td::frontend
