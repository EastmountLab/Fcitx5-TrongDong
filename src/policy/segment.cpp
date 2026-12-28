/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "segment.hpp"
#include "dictionary.hpp"
#include "plan.hpp"
#include "word.hpp"
#include <array>

namespace td {
BronzeCoreSegmentOptions segmentOptions(const TdEngine& e, Codec codec) {
    return {[](void* data, const char* text, size_t count) {
                return static_cast<const Lexicon*>(data)->word({text, count}) == Word::Accept ? 1
                                                                                              : 0;
            },
            const_cast<Lexicon*>(e.lexicon.get()), e.dictionary ? &e.dictionary->index : nullptr,
            outputNfd(codec, e.nfd)};
}
void segmentStep(const TdEngine& e, TdContext& c, Lane lane, const std::optional<Snapshot>& snap,
                 uint32_t key, TdPlan& plan) {
    const bool active = c.segment.count != 0;
    if (key == TD_ESCAPE) {
        cancelWord(c, lane, snap, plan);
        return;
    }
    if (!active && (key == 0 || key == 8 || key >= TD_RAW))
        return;
    auto next = c.segment;
    const auto map = e.keymap();
    const auto options = segmentOptions(e, c.codec);
    std::array<char, BRONZECORE_SEGMENT_OUTPUT_CAPACITY> delta{};
    const auto feed = [&] {
        const auto edit =
            bronzecore_segment_edit(&next, &map, c.typing.cfg, key, &options, delta.data(), delta.size());
        return edit.key == BRONZECORE_SEGMENT_BUFFERED &&
               (edit.status == BRONZECORE_SEGMENT_OK || edit.status == BRONZECORE_SEGMENT_LITERAL);
    };
    TdPlan final{};
    if ((key == 8 || printable(key)) && feed()) {
        plan.consume = 1;
    } else {
        if (active) {
            const string_view rawText(c.segment.keys, c.segment.count);
            if (key == TD_RAW) {
                append(final, rawText);
                plan.consume = 1;
            } else if (key == TD_MACRO) {
                const auto* match = explicitExpansion(*e.lexicon, rawText,
                                                      {c.segment.visible, c.segment.visible_bytes});
                if (!match || match->size() > maxExpansion || !append(final, *match)) {
                    if (lane == Lane::Preedit)
                        preedit(plan, c.owned);
                    return;
                }
                plan.consume = 1;
            } else if (key >= TD_SUGGEST_1 && key < TD_SUGGEST_END) {
                if (lane == Lane::Preedit)
                    preedit(plan, c.owned);
                return;
            } else if ((key != TD_SETTLE || lane == Lane::Preedit) &&
                       e.lexicon->word(rawText) == Word::KeepRaw) {
                append(final, rawText);
            } else {
                const auto* match = c.typing.macrosAuto && printable(key) && nonWord(key)
                                        ? e.lexicon->automatic(rawText)
                                        : nullptr;
                append(final, match && match->size() <= maxExpansion
                                  ? string_view(*match)
                                  : string_view(c.segment.visible, c.segment.visible_bytes));
            }
        }
        next = {};
        if (printable(key) && feed() && final.commit_len + next.visible_bytes <= maxExpansion) {
            plan.consume = 1;
        } else {
            next = {};
        }
    }
    std::string shownStorage, finalStorage;
    const string_view nextRaw(next.keys, next.count);
    const bool keepRaw = lane == Lane::Preedit && e.lexicon->keepRawPrefix(nextRaw);
    const auto visible = keepRaw ? nextRaw : string_view(next.visible, next.visible_bytes);
    const auto shown = projectCodec(c.codec, visible, shownStorage, sizeof plan.preedit);
    if (!literalCommit(lane, key, final, plan))
        return;
    const auto output = projectCodec(c.codec, {final.commit, final.commit_len}, finalStorage,
                                     sizeof plan.commit - shown.size());
    if (!ownedPlan(c, lane, snap, output, shown, e.nfd, plan))
        return;
    c.segment = next;
    setOwned(c, lane, shown, key, plan);
}

} // namespace td
