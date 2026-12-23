// SPDX-License-Identifier: GPL-3.0-or-later
#include "reopen.hpp"
#include "canonical.hpp"
#include "plan.hpp"
#include "state.hpp"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <utf8proc.h>
#include <utility>

namespace td {
namespace {
utf8proc_category_t category(string_view text) {
    int32_t scalar = 0;
    const auto* bytes = reinterpret_cast<const uint8_t*>(text.data());
    if (utf8proc_iterate(bytes, text.size(), &scalar) <= 0)
        return UTF8PROC_CATEGORY_CN;
    return utf8proc_category(scalar);
}
bool mark(utf8proc_category_t cat) {
    return cat >= UTF8PROC_CATEGORY_MN && cat <= UTF8PROC_CATEGORY_ME;
}
bool wordPart(utf8proc_category_t cat) {
    return (cat >= UTF8PROC_CATEGORY_LU && cat <= UTF8PROC_CATEGORY_NO) ||
           cat == UTF8PROC_CATEGORY_PC;
}

struct Range {
    size_t start, end;
};
std::optional<Range> wordAt(const Snapshot& snap) {
    auto [start, end] = Range{snap.byteCursor, snap.byteCursor};
    while (start) {
        auto previous = start - 1;
        while (previous && continuation(snap.text[previous]))
            --previous;
        if (!wordPart(category(snap.text.substr(previous, start - previous))))
            break;
        start = previous;
        if (end - start >= BRONZECORE_OUTPUT_CAPACITY)
            return std::nullopt;
    }
    if (start == end)
        return std::nullopt;
    while (end < snap.text.size()) {
        auto next = end + 1;
        while (next < snap.text.size() && continuation(snap.text[next]))
            ++next;
        const auto cat = category(snap.text.substr(end, next - end));
        if (!wordPart(cat))
            break;
        if (end == snap.byteCursor && mark(cat))
            return std::nullopt; // The cursor splits a letter from its marks.
        end = next;
        if (end - start >= BRONZECORE_OUTPUT_CAPACITY)
            return std::nullopt;
    }
    return Range{start, end};
}

size_t afterLetters(string_view text, size_t count) {
    size_t at = 0;
    while (at < text.size()) {
        auto next = at + 1;
        while (next < text.size() && continuation(text[next]))
            ++next;
        if (!mark(category(text.substr(at, next - at)))) {
            if (!count)
                break;
            --count;
        }
        at = next;
    }
    return at;
}

void adopt(TdContext& c, const Snapshot& snap, string_view old) {
    c.owned = old;
    c.expected = snap.text;
    c.cursor = snap.cursor;
    c.lane = Lane::Surrounding;
}

bool replaceAtCursor(TdContext& c, const Snapshot& snap, Range range, string_view next,
                     size_t split, TdPlan& plan) {
    if (range.start + next.size() + snap.text.size() - range.end > maxSurround ||
        !append(plan, next))
        return false;
    plan.erase = scalarCount(snap.text.substr(range.start, snap.byteCursor - range.start));
    plan.erase_after = scalarCount(snap.text.substr(snap.byteCursor, range.end - snap.byteCursor));
    plan.commit_cursor = scalarCount(next.substr(0, split));
    plan.consume = plan.surrounding_edit = 1;
    c.expected = snap.text.substr(0, range.start);
    c.expected.append(next);
    c.expected.append(snap.text.substr(range.end));
    c.cursor = snap.cursor - plan.erase + plan.commit_cursor;
    c.echo = TdContext::Echo{range.start,
                             range.start + next.size(),
                             snap.text.size() - range.end,
                             snap.cursor,
                             snap.revision,
                             std::string(snap.text),
                             true};
    return true;
}

bool applyReopen(TdContext& c, const Snapshot& snap, Range range, const BronzeCore& next,
                 string_view shown, bool canPlaceCursor, bool nfd, TdPlan& plan) {
    const auto left = snap.text.substr(range.start, snap.byteCursor - range.start);
    const auto right = snap.text.substr(snap.byteCursor, range.end - snap.byteCursor);
    if (!right.empty()) {
        size_t letters = 0;
        for (const auto ch : fcitx::utf8::MakeUTF8CharRange(left))
            letters += !mark(utf8proc_category(ch));
        const auto split = afterLetters(shown, letters);
        if (!canonicalEqual(right, shown.substr(split)))
            return canPlaceCursor && replaceAtCursor(c, snap, range, shown, split, plan);
        adopt(c, snap, left);
        if (!ownedPlan(c, Lane::Surrounding, snap, shown.substr(0, split), {}, nfd, plan))
            return false;
        plan.consume = 1;
        setOwned(c, Lane::Surrounding, {}, 0, plan);
        return true;
    }
    adopt(c, snap, left);
    if (!ownedPlan(c, Lane::Surrounding, snap, {}, shown, nfd, plan))
        return false;
    c.core = next;
    c.outputEdited = true;
    c.reopened = left;
    plan.consume = 1;
    setOwned(c, Lane::Surrounding, shown, 0, plan);
    return true;
}
} // namespace

bool reopenWord(const TdEngine& e, TdContext& c, const Snapshot& snap, bool canPlaceCursor,
                uint32_t key, TdPlan& plan) {
    if (!printable(key) || (c.codec != Codec::Unicode && c.codec != Codec::UnicodeNfd))
        return false;
    const auto lower = key >= 'A' && key <= 'Z' ? key + ('a' - 'A') : key;
    const auto map = e.keymap();
    const bool trigger =
        e.indexed
            ? e.indexed->index.start[lower] != e.indexed->index.start[lower + 1]
            : map.count && std::any_of(map.rules, map.rules + map.count,
                                       [&](BronzeCoreRule rule) { return (rule & 0xff) == lower; });
    if (!trigger)
        return false;
    const auto range = wordAt(snap);
    if (!range)
        return false;
    const std::string old(snap.text.substr(range->start, range->end - range->start));
    const auto* input = reinterpret_cast<const uint8_t*>(old.c_str());
    const std::unique_ptr<uint8_t, decltype(&std::free)> nfcText(utf8proc_NFC(input), &std::free);
    if (!nfcText)
        return false;
    const auto* normalized = reinterpret_cast<const char*>(nfcText.get());
    if (e.lexicon->word(old) == Word::KeepRaw || e.lexicon->word(normalized) == Word::KeepRaw)
        return false;
    const auto cfg = static_cast<BronzeCoreConfig>(e.cfg & ~(3u << BRONZECORE_RESTORE_SHIFT));
    BronzeCore original{};
    if (!bronzecore_import(&original, cfg, normalized))
        return false;
    auto next = original;
    if (!e.feed(next, cfg, key) || next.n != original.n ||
        (next.tone == original.tone && !std::memcmp(next.c, original.c, next.n)))
        return false; // An ordinary append is not a request to edit existing text.
    const bool nfd = outputNfd(c.codec, e.nfd);
    WordBuffer buffer{};
    std::string storage;
    const auto shown = renderCodec(c.codec, e.nfd, next, cfg, buffer, storage, buffer.size());
    if (shown.empty() || canonicalEqual(old, shown))
        return false;
    return applyReopen(c, snap, *range, next, shown, canPlaceCursor, nfd, plan);
}

} // namespace td
