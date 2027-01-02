/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "completion.hpp"
#include "canonical.hpp"
#include "plan.hpp"
#include "snapshot.hpp"
#include "text.hpp"
#include <algorithm>
#include <utility>

namespace td {
std::optional<std::string> completionSnapshot(const TdContext& c, const TdFrame& f) {
    if (c.lane != Lane::Surrounding || c.owned.empty() || c.outputEdited ||
        (c.codec != Codec::Unicode && c.codec != Codec::UnicodeNfd) || !focused(f) ||
        !(f.flags & TD_SURROUNDING) || f.cursor == f.anchor || !c.completionAfter ||
        f.surrounding_revision <= *c.completionAfter ||
        // The text echo, completion text and selection position may arrive separately.
        f.surrounding_revision - *c.completionAfter > 3 || (c.echo && c.echo->selectedAnchor))
        return std::nullopt;
    const auto text = view(f.surrounding, maxSurround);
    if (!text)
        return std::nullopt;
    const auto start = byteAt(*text, std::min(f.cursor, f.anchor));
    const auto end = byteAt(*text, std::max(f.cursor, f.anchor));
    if (!start || !end || *end - *start > 512 ||
        anyScalar(text->substr(*start, *end - *start), control))
        return std::nullopt;

    std::string withoutSelection(text->substr(0, *start));
    withoutSelection.append(text->substr(*end));
    const Snapshot collapsed{withoutSelection, *start, std::min(f.cursor, f.anchor),
                             f.surrounding_revision};
    if (!c.matches(collapsed))
        return std::nullopt;
    return withoutSelection;
}

bool earlierCompletion(const TdContext& c, const TdFrame& f) {
    if (!c.echo || !c.echo->selectedAnchor || c.echo->originalCursor != f.cursor ||
        *c.echo->selectedAnchor != f.anchor || !(f.flags & TD_SURROUNDING))
        return false;
    const auto text = view(f.surrounding, maxSurround);
    return text && *text == c.echo->beforeDelete;
}

bool continueCompletion(const TdEngine& e, TdContext& c, const TdFrame& f, uint32_t key,
                        TdPlan& plan) {
    if (!printable(key))
        return false; // Navigation, acceptance and cancellation remain application actions.
    const auto collapsed = completionSnapshot(c, f);
    if (!collapsed)
        return false;
    auto virtualFrame = f;
    virtualFrame.cursor = virtualFrame.anchor = std::min(f.cursor, f.anchor);
    virtualFrame.surrounding = {collapsed->data(), collapsed->size()};
    auto next = c;
    TdPlan edit{};
    step(e, next, virtualFrame, key, edit);
    if (!edit.consume || edit.wait_snapshot)
        return false;
    if (!edit.erase && !edit.erase_after && edit.commit_len) {
        c = std::move(next);
        plan = edit;
    } else if (edit.erase && (f.flags & TD_DELETE_SELECTION)) {
        // The Fcitx D-Bus frontend counts the whole range, including selection.
        const auto low = std::min(f.cursor, f.anchor);
        const auto high = std::max(f.cursor, f.anchor);
        c = std::move(next);
        plan = edit;
        plan.erase += f.cursor - low;
        plan.erase_after = high - f.cursor;
        if (c.echo) {
            c.echo->beforeDelete.assign(f.surrounding.data, f.surrounding.len);
            c.echo->originalCursor = f.cursor;
            c.echo->selectedAnchor = f.anchor;
            c.echo->positioned = true;
        }
    } else if (edit.erase) {
        // Some frontend protocols count deletions outside the selection,
        // others include it. Collapse through commit first; only the next
        // confirmed snapshot may authorize a surrounding deletion.
        const auto original = view(f.surrounding, maxSurround);
        const auto at = byteAt(c.expected, c.cursor);
        if (!original || !at)
            return false;
        c.echo = TdContext::Echo{*at,
                                 *at,
                                 c.expected.size() - *at,
                                 f.cursor,
                                 f.surrounding_revision,
                                 std::string(*original),
                                 true,
                                 f.anchor};
        plan.consume = 1;
        plan.wait_snapshot = 1;
    } else {
        c = std::move(next);
        plan = edit;
        return true; // A handled key without visible output leaves the suggestion intact.
    }
    plan.surrounding_edit = plan.replace_selection = 1;
    return true;
}
uint32_t rawKeyEraseForSelection(const TdFrame& f, string_view ownedBefore, const TdPlan& plan) {
    if (!(f.flags & TD_SURROUNDING) || f.cursor == f.anchor || ownedBefore.empty())
        return plan.erase;
    const auto text = view(f.surrounding, maxSurround);
    if (!text)
        return plan.erase;
    const auto cursorByte = byteAt(*text, f.cursor);
    const auto anchorByte = byteAt(*text, f.anchor);
    if (!cursorByte || !anchorByte)
        return plan.erase;
    if (f.anchor > f.cursor) {
        // Chromium inline autocomplete selects the completion suffix to the
        // right of the cursor. The first Backspace clears that selection, so
        // every erase of owned text left of the cursor needs one extra step.
        if (*anchorByte <= *cursorByte ||
            !canonicalSuffix(text->substr(0, *cursorByte), ownedBefore))
            return plan.erase;
        return plan.erase > 0 ? plan.erase + 1 : plan.erase;
    }
    // Left-side selection contained in the owned text. The first commit key
    // replaces the selection; count the Backspaces relative to that.
    const auto selected = text->substr(*anchorByte, *cursorByte - *anchorByte);
    const size_t selectedCount = scalarCount(selected);
    const size_t ownedScalars = scalarCount(ownedBefore);
    if (selectedCount == 0 || selectedCount > ownedScalars)
        return plan.erase;
    const auto ownedAt = byteAt(ownedBefore, ownedScalars - selectedCount);
    if (!ownedAt || !canonicalEqual(selected, ownedBefore.substr(*ownedAt)) ||
        !canonicalSuffix(text->substr(0, *anchorByte), ownedBefore.substr(0, *ownedAt)))
        return plan.erase;
    if (plan.erase < selectedCount)
        return plan.erase; // Not verified as a pure owned-text edit.
    if (plan.erase == selectedCount)
        return plan.commit_len ? 0 : 1;
    return plan.erase - selectedCount + 1;
}
} // namespace td
