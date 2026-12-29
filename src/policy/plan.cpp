/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "plan.hpp"
#include "state.hpp"
#include <array>
#include <cstring>

namespace td {
bool append(TdPlan& plan, string_view text) {
    if (text.size() > sizeof plan.commit - plan.commit_len) {
        return false;
    }
    if (!text.empty()) {
        std::memcpy(plan.commit + plan.commit_len, text.data(), text.size());
        plan.commit_len += static_cast<uint32_t>(text.size());
    }
    return true;
}
bool preedit(TdPlan& plan, string_view value) {
    if (value.size() > sizeof plan.preedit) {
        return false;
    }
    if (!value.empty()) {
        std::memcpy(plan.preedit, value.data(), value.size());
    }
    plan.preedit_len = static_cast<uint32_t>(value.size());
    return true;
}
namespace {
// The Vietnamese NFD encoder uses combining marks in U+0300..U+036F.
bool combiningMarkAt(string_view text, size_t offset) {
    if (offset + 1 >= text.size())
        return false;
    const auto lead = static_cast<unsigned char>(text[offset]);
    const auto tail = static_cast<unsigned char>(text[offset + 1]);
    return lead == 0xcc || (lead == 0xcd && tail <= 0xaf);
}

size_t previousScalar(string_view text, size_t offset) {
    do {
        --offset;
    } while (offset && continuation(text[offset]));
    return offset;
}

#if TD_WITH_DIRECT
size_t graphemeCount(string_view text) {
    size_t count = 0;
    for (size_t i = 0; i < text.size();) {
        if (i == 0 || !combiningMarkAt(text, i))
            ++count;
        ++i;
        while (i < text.size() && continuation(text[i]))
            ++i;
    }
    return count;
}
#endif

#if TD_WITH_DIRECT
enum class EditBoundary { Scalar, AnchorInsertedMark, AnchorEitherMark };
#else
enum class EditBoundary { Scalar, AnchorInsertedMark };
#endif

struct SuffixEdit {
    size_t prefixBytes;
    string_view removed;
    string_view inserted;
};

// A suffix replacement keeps only the common prefix. Its coordinates belong
// to the real old text, even if an NFD form was used to verify that text.
SuffixEdit suffixEdit(string_view oldText, string_view newText, EditBoundary boundary) {
    size_t prefix = 0;
    while (prefix < oldText.size() && prefix < newText.size() &&
           oldText[prefix] == newText[prefix])
        ++prefix;
    while (prefix && prefix < newText.size() && continuation(newText[prefix]))
        --prefix;
#if TD_WITH_DIRECT
    if (prefix && boundary != EditBoundary::Scalar &&
        (combiningMarkAt(newText, prefix) ||
         (boundary == EditBoundary::AnchorEitherMark && combiningMarkAt(oldText, prefix)))) {
#else
    if (prefix && boundary != EditBoundary::Scalar && combiningMarkAt(newText, prefix)) {
#endif
        do {
            prefix = previousScalar(oldText, prefix);
        } while (prefix && combiningMarkAt(oldText, prefix));
    }
    return {prefix, oldText.substr(prefix), newText.substr(prefix)};
}

string_view editText(std::array<char, maxExpansion>& buffer, string_view first,
                     string_view second) {
    if (!first.empty())
        std::memcpy(buffer.data(), first.data(), first.size());
    if (!second.empty())
        std::memcpy(buffer.data() + first.size(), second.data(), second.size());
    return {buffer.data(), first.size() + second.size()};
}
} // namespace

bool ownedPlan(TdContext& c, Lane lane, const std::optional<Snapshot>& snap, string_view finalWord,
               string_view next, bool unicodeNfd, TdPlan& plan) {
    if (lane == Lane::Preedit) {
        return append(plan, finalWord) && preedit(plan, next);
    }
    const auto fail = [&] {
        c.clear();
        plan = {};
        return false;
    };
    if (finalWord.size() + next.size() > maxExpansion)
        return fail();
#if TD_WITH_DIRECT
    const bool useSnapshot = !isDirect(lane);
#else
    constexpr bool useSnapshot = true;
#endif
    if (useSnapshot && !snap)
        return fail();

    auto actual = std::optional<string_view>{c.owned};
    if (useSnapshot && !c.owned.empty())
        actual = c.matchedOwned(*snap);
    if (!actual)
        return fail();

    std::array<char, maxExpansion> bytes;
    const auto preserved = editText(bytes, finalWord, next);
    if (preserved == c.owned)
        return true;
    const bool nfd = outputNfd(c.codec, unicodeNfd);
#if TD_WITH_DIRECT
    const auto boundary = useSnapshot
                              ? (nfd ? EditBoundary::Scalar : EditBoundary::AnchorInsertedMark)
                              : (nfd && !c.graphemeErase ? EditBoundary::Scalar
                                                         : EditBoundary::AnchorEitherMark);
#else
    const auto boundary = nfd ? EditBoundary::Scalar : EditBoundary::AnchorInsertedMark;
#endif
    const auto edit = suffixEdit(*actual, preserved, boundary);
#if TD_WITH_DIRECT
    const auto count = [](string_view text, bool grapheme) {
        return grapheme ? graphemeCount(text) : scalarCount(text);
    };
    const auto erase = useSnapshot ? count(edit.removed, false)
                                   : count(edit.removed, c.graphemeErase);
#else
    const auto erase = scalarCount(edit.removed);
#endif
    if ((useSnapshot && erase > snap->cursor) || !append(plan, edit.inserted))
        return fail();
    plan.erase = static_cast<uint32_t>(erase);
    if (!useSnapshot)
        return true;

    if (plan.erase || plan.commit_len) {
        const auto from = snap->byteCursor - actual->size() + edit.prefixBytes;
        if (snap->text.size() - snap->byteCursor + from + plan.commit_len > maxSurround) {
            return fail();
        }
        const string_view commit(plan.commit, plan.commit_len);
        c.expected = snap->text.substr(0, from);
        c.expected.append(commit);
        c.expected.append(snap->text.substr(snap->byteCursor));
        c.cursor = static_cast<uint32_t>(snap->cursor - erase + scalarCount(commit));
        if (c.expected != snap->text || c.cursor != snap->cursor) {
            c.echo = TdContext::Echo{from,
                                     from + commit.size(),
                                     snap->text.size() - snap->byteCursor,
                                     snap->cursor,
                                     snap->revision,
                                     erase ? std::string(snap->text) : std::string{}};
        }
        if (!next.empty())
            c.completionAfter = snap->revision;
        plan.surrounding_edit = 1;
    } else if (!c.owned.empty()) {
        c.expected = snap->text;
        c.cursor = snap->cursor;
    }
    return true;
}

void setOwned(TdContext& c, Lane lane, string_view shown, uint32_t key, const TdPlan& plan) {
    c.owned = shown;
    c.lane = shown.empty() ? std::nullopt : std::optional{lane};
    if (key == TD_RAW && plan.consume)
        c.literal = true;
    if (shown.empty()) {
        c.reopened.clear();
        c.completionAfter.reset();
    }
    if (shown.empty() && !c.echo) {
        c.expected.clear();
        c.cursor = 0;
    }
}

// Commit printable delimiters on the same channel as text. In Surrounding
// this also accounts for the delimiter in the next expected snapshot.
bool literalCommit(Lane lane, uint32_t key, TdPlan& final, TdPlan& plan) {
    if (lane == Lane::Pass || plan.consume || !printable(key))
        return true;
    const auto ch = static_cast<char>(key);
    if (!append(final, {&ch, 1}))
        return false;
    plan.consume = 1;
    return true;
}

void cancelWord(TdContext& c, Lane lane, const std::optional<Snapshot>& snap, TdPlan& plan) {
    if (c.owned.empty())
        return;
#if TD_WITH_DIRECT
    if ((lane == Lane::Surrounding || isDirect(lane)) &&
#else
    if (lane == Lane::Surrounding &&
#endif
        !ownedPlan(c, lane, snap, c.reopened, {}, false, plan))
        return;
    c.core = {};
    c.segment = {};
    c.rawPreedit = TdContext::RawPreedit::Off;
    c.outputEdited = false;
    c.editedPrefix.clear();
    setOwned(c, lane, {}, TD_ESCAPE, plan);
    plan.consume = 1;
}

} // namespace td
