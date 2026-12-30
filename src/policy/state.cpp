/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "state.hpp"
#include "canonical.hpp"
#include "keymap.hpp"
#include "text.hpp"

void TdContext::clear() {
    core = {};
    segment = {};
    rawPreedit = RawPreedit::Off;
    lane.reset();
    literal = outputEdited = false;
    editedPrefix.clear();
    reopened.clear();
    completionAfter.reset();
    cold.reset();
    echo.reset();
    cursor = 0;
    expected.clear();
    owned.clear();
}

void TdContext::appChanged(const TdFrame& f) {
    const auto next = td::application(f);
    if (app != next) {
        clear();
        app = next;
    }
}

std::optional<std::string_view> TdContext::matchedOwned(const td::Snapshot& s) const {
    const auto left = s.text.substr(0, s.byteCursor);
    if (cursor == s.cursor && expected == s.text && left.ends_with(owned))
        return left.substr(left.size() - owned.size());
    if ((codec != td::Codec::Unicode && codec != td::Codec::UnicodeNfd) ||
        (echo && (s.revision <= echo->originalRevision || matchesEarlierEcho(s))))
        return std::nullopt;
    const auto expectedAt = td::byteAt(expected, cursor);
    if (!expectedAt)
        return std::nullopt;
    const std::string_view predicted(expected);
    const auto expectedLeft = predicted.substr(0, *expectedAt);
    if (!expectedLeft.ends_with(owned) ||
        !td::canonicalEqual(predicted.substr(*expectedAt), s.text.substr(s.byteCursor)))
        return std::nullopt;
    const auto start = td::canonicalSuffix(left, owned);
    if (!start || !td::canonicalEqual(expectedLeft.substr(0, *expectedAt - owned.size()),
                                      left.substr(0, *start)))
        return std::nullopt;
    return left.substr(*start);
}

bool TdContext::syncSurroundingEdit(const td::Snapshot& s) {
    if (lane != td::Lane::Surrounding || owned.empty() || cursor != s.cursor)
        return false;
    const auto expectedAt = td::byteAt(expected, cursor);
    if (!expectedAt || *expectedAt < owned.size() || s.byteCursor < owned.size())
        return false;
    const auto expectedLeft = std::string_view(expected).substr(0, *expectedAt);
    const auto currentLeft = s.text.substr(0, s.byteCursor);
    if (!expectedLeft.ends_with(owned) || !currentLeft.ends_with(owned))
        return false;
    const auto expectedPrefix = expectedLeft.substr(0, expectedLeft.size() - owned.size());
    const auto currentPrefix = currentLeft.substr(0, currentLeft.size() - owned.size());
    if (!td::canonicalEqual(expectedPrefix, currentPrefix))
        return false;
    expected.assign(s.text);
    cursor = s.cursor;
    return true;
}

bool TdContext::matchesEarlierEcho(const td::Snapshot& s) const {
    if (!echo)
        return false;
    const auto& edit = *echo;
    if (!edit.beforeDelete.empty() && s.cursor == edit.originalCursor &&
        s.text == edit.beforeDelete)
        return true;
    // A compositor/toolkit can report the deletion and the append in
    // separate updates. Accept such snapshots only as lag, not proof.
    const std::string_view predicted(expected);
    return s.byteCursor >= edit.start && s.byteCursor <= edit.end &&
           s.text.substr(0, s.byteCursor) == predicted.substr(0, s.byteCursor) &&
           s.text.substr(s.byteCursor) == predicted.substr(predicted.size() - edit.suffix);
}

void TdContext::confirmEcho() {
    echo.reset();
    if (!lane) {
        expected.clear();
        cursor = 0;
    }
}

BronzeCoreKeymap TdEngine::keymap() const {
    return indexed ? BronzeCoreKeymap{indexed->rules.data(), indexed->rules.size()}
                   : td::builtinMap(map);
}

namespace {
bool competingToneKeys(BronzeCoreKeymap rules, const BronzeCore& state, uint32_t key) {
    const auto lower = td::lowerAscii(key);
    // This heuristic resolves literal-letter collisions, not dedicated digit
    // or punctuation modifiers that were explicitly typed.
    if (lower - 'a' >= 26 || state.raw_n < 4 ||
        lower != td::lowerAscii(state.raw[state.raw_n - 2]))
        return false;
    const auto repeated = td::toneRule(rules, key);
    if (!repeated || !*repeated)
        return false;
    bool afterVowel = false;
    unsigned firstTone = 0;
    for (unsigned i = 0; i < state.raw_n - 2u; ++i) {
        const auto ch = td::lowerAscii(state.raw[i]);
        if (ch > 127)
            continue;
        if (std::string_view("aeiouy").find(static_cast<char>(ch)) != std::string_view::npos)
            afterVowel = true;
        if (!afterVowel || ch - 'a' >= 26)
            continue;
        const auto tone = td::toneRule(rules, ch);
        if (tone && *tone && *tone != *repeated) {
            if (firstTone && firstTone != *tone)
                return true;
            firstTone = *tone;
        }
    }
    return false;
}
} // namespace

int TdEngine::feed(BronzeCore& state, BronzeCoreConfig config, uint32_t key) const {
    const auto rules = keymap();
    const auto lower = td::lowerAscii(key);
    // A clear-only key with nothing to clear should not swallow literal input.
    if (!state.tone && lower < clearTone.size() && clearTone[lower]) {
        if (lower - 'a' >= 26)
            return 0; // Let normal literal/boundary handling handle digits and punctuation.
        key = BRONZECORE_ESCAPE(key);
    }
    const auto consumed = indexed ? bronzecore_key_indexed(&state, &indexed->index, config, key)
                                  : bronzecore_key(&state, &rules, config, key);
    // Keep ordinary repeat-to-undo, but don't let a repeat suppress spelling
    // restoration after several competing tones leave an invalid candidate.
    if (consumed && key != 8 && state.literal_undo && !state.seed_n &&
        BRONZECORE_GET(config, BRONZECORE_SPELL_SHIFT, 3) &&
        BRONZECORE_GET(config, BRONZECORE_RESTORE_SHIFT, 3) &&
        competingToneKeys(rules, state, key) && !bronzecore_valid(&state, config))
        state.literal_undo = 0;
    return consumed;
}

TdTyping TdEngine::typingFor(std::string_view app) const {
    TdTyping current{cfg, macrosAuto, suggestions};
    if (const auto it = profiles.find(app); it != profiles.end()) {
        const auto& profile = it->second;
        if (profile.restore) {
            current.cfg &= static_cast<BronzeCoreConfig>(~(3u << BRONZECORE_RESTORE_SHIFT));
            current.cfg |= BRONZECORE_CFG(*profile.restore, BRONZECORE_RESTORE_SHIFT);
        }
        current.macrosAuto = profile.macrosAuto.value_or(macrosAuto) != 0;
        current.suggestions = profile.suggestions.value_or(suggestions) != 0;
    }
    return current;
}

uint8_t TdEngine::requested(const TdFrame& f) const {
    if (const auto it = profiles.find(td::application(f));
        it != profiles.end() && it->second.mode) {
        return *it->second.mode;
    }
    return mode;
}

td::Codec TdEngine::outputCodec(const TdFrame& f) const {
    if (const auto it = profiles.find(td::application(f));
        it != profiles.end() && it->second.encoding)
        return static_cast<td::Codec>(*it->second.encoding);
    return static_cast<td::Codec>(codec);
}

#if TD_WITH_DIRECT
uint8_t TdEngine::requestedFallback(const TdFrame& f) const {
    if (const auto it = profiles.find(td::application(f));
        it != profiles.end() && it->second.fallback)
        return *it->second.fallback;
    return fallback;
}

bool TdEngine::graphemeErase(const TdFrame& f) const {
#if TD_WITH_EBPF
    if (const auto it = profiles.find(td::application(f));
        it != profiles.end() && it->second.erase)
        return *it->second.erase == 1U;
#else
    (void)f;
#endif
    return true;
}
#endif

bool TdEngine::wantsSurrounding(const TdFrame& f) const {
#if TD_WITH_DIRECT
    const auto mode = requested(f);
    return mode == 1 ||
           (td::isDirectMode(mode) && (f.flags & TD_DAEMON_UNAVAILABLE) && requestedFallback(f) == 2);
#else
    return requested(f) == 1;
#endif
}

td::Lane TdEngine::delivery(const TdContext& c, const TdFrame& f) const {
    if (!td::focused(f))
        return td::Lane::Pass;
#if TD_WITH_DIRECT
    if (c.lane && !(td::isDirect(*c.lane) && (f.flags & TD_DAEMON_UNAVAILABLE)))
#else
    if (c.lane)
#endif
        return *c.lane;
    switch (requested(f)) {
    case 0:
        return td::hasPreedit(f) ? td::Lane::Preedit : td::Lane::Pass;
    case 1:
        // Android supplies surrounding snapshots asynchronously. Compose new
        // words independently of editor feedback. A verified committed word
        // can still be reopened by the Surrounding path in step().
        if ((f.flags & TD_ANDROID_EDITOR) && td::hasPreedit(f))
            return td::Lane::Preedit;
        return td::snapshot(f) ? td::Lane::Surrounding : td::Lane::Pass;
#if TD_WITH_DIRECT
#if TD_WITH_EBPF
    case TD_MODE_EBPF:
#endif
#if TD_WITH_UINPUT
    case TD_MODE_UINPUT:
#endif
        if (!(f.flags & TD_DAEMON_UNAVAILABLE)) {
#if TD_WITH_UINPUT
            if (requested(f) == TD_MODE_UINPUT)
                return td::Lane::Uinput;
#endif
#if TD_WITH_EBPF
            return td::Lane::Ebpf;
#endif
        }
        switch (requestedFallback(f)) {
        case 1:
            return td::hasPreedit(f) ? td::Lane::Preedit : td::Lane::Pass;
        case 2:
            return td::snapshot(f) ? td::Lane::Surrounding : td::Lane::Pass;
        default:
            return td::Lane::Pass;
        }
#endif
    default:
        return td::Lane::Pass;
    }
}
