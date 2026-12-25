/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "echo.hpp"
#include "plan.hpp"
#include "segment.hpp"
#include "word.hpp"
#include <array>

namespace td {
// While waiting for confirmation, the predicted snapshot permits literal appends only.
bool appendWhileAwaitingEcho(const TdEngine& e, TdContext& c, uint32_t key, TdPlan& plan) {
    if (!c.echo || (c.lane && c.lane != Lane::Surrounding) || !printable(key) ||
        c.expected.size() >= maxSurround)
        return false;
    if (plan.commit_len == sizeof plan.commit)
        return false;
    const auto at = byteAt(c.expected, c.cursor);
    if (!at)
        return false;
    const auto ch = static_cast<char>(key);
    std::string projected;
    if (projectCodec(c.codec, {&ch, 1}, projected, sizeof plan.preedit) != string_view(&ch, 1))
        return false;
    const auto matchesLiteral = [&](string_view rendered) {
        return rendered.size() == c.owned.size() + 1 && rendered.starts_with(c.owned) &&
               rendered.back() == ch;
    };
    const auto map = e.keymap();
    bool boundary = false;
    if (e.autoSegment && !c.outputEdited) {
        auto next = c.segment;
        const auto options = segmentOptions(e, c.codec);
        std::array<char, BRONZECORE_SEGMENT_OUTPUT_CAPACITY> scratch{};
        const auto edit = bronzecore_segment_edit(&next, &map, c.typing.cfg, key, &options, scratch.data(),
                                                  scratch.size());
        if (edit.key == BRONZECORE_SEGMENT_BUFFERED &&
            (edit.status == BRONZECORE_SEGMENT_OK || edit.status == BRONZECORE_SEGMENT_LITERAL)) {
            if (!matchesLiteral(projectCodec(c.codec, {next.visible, next.visible_bytes}, projected,
                                             sizeof plan.preedit)))
                return false;
            c.segment = next;
        } else {
            const string_view rawText(c.segment.keys, c.segment.count);
            if (!nonWord(key) || edit.key != BRONZECORE_SEGMENT_BOUNDARY ||
                e.lexicon->word(rawText) == Word::KeepRaw ||
                (c.typing.macrosAuto && e.lexicon->automatic(rawText)))
                return false;
            c.segment = {};
            boundary = true;
        }
    } else {
        auto next = c.core;
        WordBuffer rendered{};
        const auto renderCfg =
            c.outputEdited
                ? static_cast<BronzeCoreConfig>(c.typing.cfg & ~(3u << BRONZECORE_RESTORE_SHIFT))
                : c.typing.cfg;
        if (e.feed(next, renderCfg, key)) {
            const auto shown = renderCodec(c.codec, e.nfd, next, renderCfg, rendered, projected,
                                           sizeof plan.preedit);
            std::string withPrefix;
            if (c.outputEdited) {
                withPrefix = c.editedPrefix;
                withPrefix.append(shown);
            }
            if (!matchesLiteral(c.outputEdited ? string_view(withPrefix) : shown))
                return false;
            c.core = next;
        } else {
            BronzeCore fresh{};
            if (!nonWord(key) || e.feed(fresh, c.typing.cfg, key))
                return false;
            if (!c.owned.empty() && !c.outputEdited) {
                WordBuffer rawBuffer{};
                TdPlan final{};
                std::string projected;
                if (!finish(e, c, raw(c.core, rawBuffer), true, false, final) ||
                    projectCodec(c.codec, {final.commit, final.commit_len}, projected,
                                 sizeof final.commit) != c.owned)
                    return false;
            }
            c.core = {};
            boundary = true;
        }
    }
    if (!append(plan, {&ch, 1}))
        return false;
    c.expected.insert(*at, 1, ch);
    if (boundary) {
        c.outputEdited = false;
        c.editedPrefix.clear();
        c.reopened.clear();
        c.completionAfter.reset();
        c.owned.clear();
        c.lane.reset();
    } else {
        c.owned.push_back(ch);
        c.lane = Lane::Surrounding;
        if (!e.autoSegment && !c.outputEdited)
            fillSuggestions(e, c, plan);
    }
    ++c.cursor;
    ++c.echo->end;
    plan.consume = 1;
    return true;
}

} // namespace td
