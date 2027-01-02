/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "backspace.hpp"
#include "cold_start.hpp"
#include "completion.hpp"
#include "echo.hpp"
#include "plan.hpp"
#include "reopen.hpp"
#include "segment.hpp"
#include "state.hpp"
#include "word.hpp"

namespace td {
namespace {
enum class SnapshotStatus { Ready, Handled, Invalid };

SnapshotStatus refreshSnapshot(const TdEngine& e, TdContext& c, const TdFrame& f,
                               const std::optional<Snapshot>& snap, uint32_t key, TdPlan& plan) {
    if (c.echo && snap && c.matches(*snap)) {
        c.confirmEcho();
    } else if (c.echo && snap && c.syncSurroundingEdit(*snap)) {
        c.echo.reset();
    } else if (c.echo) {
        const bool waiting = earlierCompletion(c, f) ||
                             (snap ? c.matchesEarlierEcho(*snap) : !(f.flags & TD_SURROUNDING));
        // A queued boundary must not slip past a word whose replacement is
        // still in flight. Modifier/navigation commands remain immediate.
        if (waiting && (printable(key) || key == 8 || key == TD_ESCAPE || key == TD_RAW_ESCAPE ||
                        (key >= TD_SUGGEST_1 && key < TD_SUGGEST_END))) {
            if (!c.lane)
                c.codec = e.outputCodec(f);
            // Some frontends do not publish a new snapshot after a bare
            // deletion. A following literal append can elicit its echo
            // without using the predicted snapshot as authority to delete.
            const bool deleteOnly = c.echo->start == c.echo->end && !c.echo->beforeDelete.empty();
            if (!c.echo->positioned && (!(f.flags & TD_SERIAL_ECHO) || deleteOnly) &&
                appendWhileAwaitingEcho(e, c, key, plan))
                return SnapshotStatus::Handled;
            plan.wait_snapshot = 1;
            return SnapshotStatus::Handled;
        }
        c.clear();
        return SnapshotStatus::Invalid;
    } else if (c.lane == Lane::Surrounding && (!snap || !c.matches(*snap))) {
        if (snap && c.syncSurroundingEdit(*snap))
            return SnapshotStatus::Ready;
        c.clear();
        return SnapshotStatus::Invalid;
    }
    return SnapshotStatus::Ready;
}
#if TD_WITH_DIRECT
// A fallback replay re-steps a key whose direct-lane plan was rejected
// before anything was sent, so the pre-key context is still exact. When the
// snapshot proves the context's owned text is exactly what earlier
// direct-lane keys injected into the app, re-anchor on it as Surrounding
// instead of clearing: Surrounding can erase/replace that injected text,
// while clearing restarts the syllable and loses the first key of a
// repeated-key transform (oo/dd/aa stay literal; a third press then pairs
// with the replayed second and yields "oô"). This applies even when the
// configured fallback is Preedit — Preedit cannot reconcile already-
// injected text — and the Surrounding lane then sticks only until the
// syllable boundary resets ownership. Passthrough stays untouched.
// Returns false when the caller must clear as before: genuine daemon loss,
// no snapshot, or owned text that the snapshot cannot verify.
bool migrateDirectContext(const TdEngine& e, TdContext& c, const TdFrame& f) {
    if (!(f.flags & TD_FALLBACK_REPLAY) || e.requestedFallback(f) == 0)
        return false;
    const auto snap = snapshot(f);
    if (!snap || c.owned.empty() ||
        !std::string_view(snap->text).substr(0, snap->byteCursor).ends_with(c.owned))
        return false;
    c.expected = snap->text;
    c.cursor = snap->cursor;
    c.lane = Lane::Surrounding;
    c.echo.reset();
    return true;
}
#endif
} // namespace

void step(const TdEngine& e, TdContext& c, const TdFrame& f, uint32_t key, TdPlan& plan) {
    if (!focused(f) || key == TD_DISCARD) {
        c.clear();
        return;
    }
    c.appChanged(f);
#if TD_WITH_DIRECT
    c.graphemeErase = e.graphemeErase(f);
    // A composition from a lost session cannot be transferred to a fallback lane.
    if ((f.flags & TD_DAEMON_UNAVAILABLE) && c.lane && isDirect(*c.lane) &&
        !migrateDirectContext(e, c, f))
        c.clear();
#endif
    const auto snap = snapshot(f);
    bool invalidated = false;
    const auto typing = e.typingFor(c.app);
    if (c.epoch != e.epoch || c.typing != typing) {
        if (c.lane == Lane::Preedit && hasPreedit(f))
            append(plan, c.owned);
        invalidated = c.lane == Lane::Surrounding;
        c.clear();
        c.epoch = e.epoch;
        c.typing = typing;
    }
    if (c.cold && !e.wantsSurrounding(f)) {
        c.clear();
#if TD_WITH_DIRECT
        // When the daemon returns, don't reinterpret a raw prefix that the
        // app hasn't acknowledged yet. Explicit mode changes still reset it.
        c.literal = isDirectMode(e.requested(f)) && !(f.flags & TD_DAEMON_UNAVAILABLE);
#endif
    }
    if (c.literal) {
        if (nonWord(key) && key != 8)
            c.literal = false;
        return;
    }
    if (!invalidated && continueCompletion(e, c, f, key, plan))
        return;
    const bool moved =
        !invalidated && !c.echo && c.lane == Lane::Surrounding && snap && c.cursor != snap->cursor;
    switch (refreshSnapshot(e, c, f, snap, key, plan)) {
    case SnapshotStatus::Handled:
        return;
    case SnapshotStatus::Invalid:
        invalidated = true;
        break;
    case SnapshotStatus::Ready:
        break;
    }
    if (c.lane == Lane::Preedit && !hasPreedit(f)) {
        append(plan, c.owned);
        c.clear();
        return;
    }
    if (!c.lane)
        c.codec = e.outputCodec(f);
    const bool androidPreedit = (f.flags & TD_ANDROID_EDITOR) && hasPreedit(f) &&
                                e.requested(f) == 1;
    if (!androidPreedit && !invalidated && !c.lane && !c.echo && e.wantsSurrounding(f) &&
        continueColdStart(e, c, f, snap, key, plan))
        return;
    const auto lane = e.delivery(c, f);
    if ((lane == Lane::Surrounding || androidPreedit) && !c.lane && snap &&
        (!invalidated || moved) &&
        reopenWord(e, c, *snap, f.flags & TD_COMMIT_CURSOR, key, plan))
        return;
    if (invalidated || lane == Lane::Pass)
        return;
#if TD_WITH_EBPF
    plan.from_ebpf = lane == Lane::Ebpf;
#endif
#if TD_WITH_UINPUT
    plan.from_uinput = lane == Lane::Uinput;
#endif
    if (lane == Lane::Preedit && restorePreeditStep(e, c, key, plan))
        return;
    if (key == TD_RAW_ESCAPE)
        key = c.reopened.empty() ? TD_RAW : TD_ESCAPE;
    if (key == 8 && planOutputBackspace(e, c, lane, snap, plan))
        return;
    if (e.autoSegment && !c.outputEdited)
        segmentStep(e, c, lane, snap, key, plan);
    else
        wordStep(e, c, lane, snap, key, plan);

#if TD_WITH_DIRECT
    // An unchanged delimiter can remain a physical key, preserving modifiers
    // held by the user. Keep replacements (including macro expansions) ordered.
    if (isDirect(lane) && printable(key) && nonWord(key) && plan.consume &&
        !plan.erase && plan.commit_len == 1 && plan.commit[0] == static_cast<char>(key)) {
        plan.commit_len = 0;
        plan.consume = 0;
    }
#endif
}

} // namespace td
