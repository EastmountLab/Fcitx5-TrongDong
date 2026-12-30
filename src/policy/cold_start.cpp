/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "cold_start.hpp"
#include "plan.hpp"
#include "segment.hpp"
#include "text.hpp"
#include "word.hpp"
#include <utf8proc.h>
#include <utility>

namespace td {
namespace {
constexpr size_t maxKeys = 64;

bool wordPart(string_view text) {
    if (text.empty())
        return false;
    int32_t cp = 0;
    if (utf8proc_iterate(reinterpret_cast<const uint8_t*>(text.data()), text.size(), &cp) <= 0)
        return true;
    const auto cat = utf8proc_category(cp);
    return (cat >= UTF8PROC_CATEGORY_LU && cat <= UTF8PROC_CATEGORY_NO) ||
           cat == UTF8PROC_CATEGORY_PC;
}

bool wordBoundary(string_view left, string_view right) {
    auto at = left.size();
    if (at) {
        do {
            --at;
        } while (at && continuation(left[at]));
        if (wordPart(left.substr(at)))
            return false;
    }
    return !wordPart(right);
}

std::optional<size_t> echoedPrefix(TdContext::ColdStart& pending, const Snapshot& snap) {
    const auto left = snap.text.substr(0, snap.byteCursor);
    const auto right = snap.text.substr(snap.byteCursor);
    for (size_t count = pending.keys.size() + 1; count--;) {
        if (!left.ends_with(string_view(pending.keys).substr(0, count)))
            continue;
        const auto before = left.substr(0, left.size() - count);
        if (!wordBoundary(before, right))
            continue;
        if (pending.anchor && (before != pending.anchor->before || right != pending.anchor->after))
            continue;
        if (!pending.anchor && count < pending.keys.size())
            pending.anchor = TdContext::ColdStart::Anchor{std::string(before), std::string(right)};
        return count;
    }
    return std::nullopt;
}

void adoptColdStart(TdContext& c, const Snapshot& snap) {
    c.owned = std::move(c.cold->keys);
    c.cold.reset();
    c.lane = Lane::Surrounding;
    c.expected = snap.text;
    c.cursor = snap.cursor;
}

void discardColdStart(TdContext& c) {
    c.core = {};
    c.segment = {};
    c.cold.reset();
}

// Local mirror used until the frontend supplies an authoritative snapshot.
// It is state for the cold-start transaction, not proof of client application.
void syncColdStartEdit(TdContext& c, string_view text) {
    c.expected.assign(text.data(), text.size());
    c.cursor = static_cast<uint32_t>(scalarCount(text));
}

bool trackPendingColdKey(const TdEngine& e, TdContext& c, uint32_t key) {
    if (!c.cold || !printable(key) || nonWord(key) || c.cold->keys.size() >= maxKeys)
        return false;
    TdContext next;
    next.core = c.core;
    next.segment = c.segment;
    next.codec = c.codec;
    next.typing = c.typing;
    TdPlan preview{};
    if (e.autoSegment)
        segmentStep(e, next, Lane::Preedit, {}, key, preview);
    else
        wordStep(e, next, Lane::Preedit, {}, key, preview);
    const string_view before(c.cold->keys);
    const string_view shown(preview.preedit, preview.preedit_len);
    if (!preview.consume || preview.commit_len || shown.size() != before.size() + 1 ||
        !shown.starts_with(before) || shown.back() != static_cast<char>(key))
        return false;
    c.core = next.core;
    c.segment = next.segment;
    c.cold->keys.push_back(static_cast<char>(key));
    syncColdStartEdit(c, c.cold->keys);
    return true;
}

bool forwardDuringColdStart(const TdEngine& e, TdContext& c, const TdFrame& f, uint32_t key,
                            TdPlan& plan) {
    const bool alreadyStarted = c.cold.has_value();
    if (!printable(key)) {
        const bool hadWord = c.cold.has_value();
        discardColdStart(c);
        if (key == 8 && hadWord)
            c.literal = true;
        return true;
    }
    TdContext next;
    next.core = c.core;
    next.segment = c.segment;
    next.codec = c.codec;
    next.typing = c.typing;
    TdPlan preview{};
    if (e.autoSegment)
        segmentStep(e, next, Lane::Preedit, {}, key, preview);
    else
        wordStep(e, next, Lane::Preedit, {}, key, preview);

    const string_view before = c.cold ? string_view(c.cold->keys) : string_view{};
    const string_view shown(preview.preedit, preview.preedit_len);
    if (preview.consume && preview.commit_len == 0 && shown.size() == before.size() + 1 &&
        shown.starts_with(before) && shown.back() == static_cast<char>(key) &&
        before.size() < maxKeys && !nonWord(key)) {
        if (!c.cold)
            c.cold = TdContext::ColdStart{{}, f.surrounding_revision, std::nullopt};
        c.core = next.core;
        c.segment = next.segment;
        c.cold->keys.push_back(static_cast<char>(key));
        syncColdStartEdit(c, c.cold->keys);
        if (!e.autoSegment)
            fillSuggestions(e, c, plan);
    } else if (alreadyStarted && preview.consume && preview.commit_len == 0 && shown != before &&
               !shown.empty() && before.size() < maxKeys) {
        // The first transform can arrive before the app has ever supplied a
        // snapshot. Replace the internally tracked raw prefix atomically;
        // waiting here would append the transformed suffix to that prefix.
        if (c.cold && shown.size() <= sizeof plan.commit && append(plan, shown)) {
            plan.consume = 1;
            plan.surrounding_edit = 1;
            plan.internal_surrounding = 1;
            plan.erase = static_cast<uint32_t>(scalarCount(before));
            c.owned = std::string(shown);
            c.lane = Lane::Surrounding;
            syncColdStartEdit(c, shown);
            c.cold.reset();
        } else {
            plan.wait_snapshot = 1;
        }
    } else {
        discardColdStart(c);
        if (!nonWord(key))
            c.literal = true; // Do not start owning just the tail of the same raw word.
    }
    return true;
}
} // namespace

bool continueColdStart(const TdEngine& e, TdContext& c, const TdFrame& f,
                       const std::optional<Snapshot>& snap, uint32_t key, TdPlan& plan) {
    if (c.codec != Codec::Unicode && c.codec != Codec::UnicodeNfd) {
        if (c.cold)
            discardColdStart(c);
        return false;
    }
    if (c.cold && snap && snap->revision > c.cold->afterRevision) {
        const auto matched = echoedPrefix(*c.cold, *snap);
        if (matched && *matched == c.cold->keys.size()) {
            adoptColdStart(c, *snap);
            return false;
        }
        // The first report can be the frontend's initial empty value, arriving
        // after raw keys were already forwarded. It is not an acknowledgement
        // that the tracked prefix disappeared; keep the internal mirror and
        // let the first transform replace it atomically.
        if (snap->text.empty() && snap->cursor == 0 && !c.cold->keys.empty()) {
            c.cold->afterRevision = snap->revision;
        } else if (matched && *matched < c.cold->keys.size()) {
            // We saw only a prefix of the raw keys. Keep the cold state, but
            // do not let the transforming key race the rest of the echo.
            trackPendingColdKey(e, c, key);
            plan.wait_snapshot = 1;
            return true;
        } else if (!matched) {
            discardColdStart(c);
            if (!nonWord(key) || key == 8)
                c.literal = true;
            return true;
        }
    }
    if (!c.cold && (snap || (f.flags & TD_SURROUNDING)))
        return false;
    if (c.cold && (f.flags & TD_SURROUNDING) && !snap) {
        discardColdStart(c); // A reported selection is not a late snapshot.
        if (!nonWord(key) || key == 8)
            c.literal = true;
        return true;
    }
    if (c.cold && key >= TD_SUGGEST_1 && key < TD_SUGGEST_END) {
        plan.wait_snapshot = 1;
        return true;
    }
    return forwardDuringColdStart(e, c, f, key, plan);
}
} // namespace td
