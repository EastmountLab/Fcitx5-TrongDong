/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "word.hpp"
#include "dictionary.hpp"
#include "plan.hpp"
#include <cstring>

namespace td {
string_view raw(const BronzeCore& core, WordBuffer& buffer) {
    return {buffer.data(), bronzecore_raw(&core, buffer.data())};
}
static string_view nfcCandidate(const BronzeCore& core, BronzeCoreConfig cfg, WordBuffer& buffer) {
    constexpr auto restore = static_cast<unsigned>(3u << BRONZECORE_RESTORE_SHIFT);
    const auto r = bronzecore_commit(&core, static_cast<BronzeCoreConfig>(cfg & ~restore),
                                     &BRONZECORE_ENCODER_UTF8, buffer.data(), buffer.size() - 1);
    const auto count = r.status == BRONZECORE_OUTPUT_OK ? r.bytes : 0;
    buffer[count] = '\0';
    return {buffer.data(), count};
}

const std::string* explicitExpansion(const Lexicon& lexicon, string_view raw,
                                     string_view composed) {
    if (const auto* value = lexicon.explicitMacro(raw))
        return value;
    if (const auto* value = lexicon.explicitMacro(composed))
        return value;
    if (const auto* value = lexicon.automatic(raw))
        return value;
    return lexicon.automatic(composed);
}

namespace {
bool restoreUntonedStop(const TdEngine& e, BronzeCoreConfig active, const BronzeCore& state,
                        string_view keys,
                        const BronzeCoreLexicon& lexicon) {
    if (state.tone || state.seed_n || state.literal_undo ||
        state.pending_key || state.raw_n != state.n + 1 ||
        BRONZECORE_GET(active, BRONZECORE_MARK_SHIFT, 1) ||
        BRONZECORE_GET(active, BRONZECORE_SPELL_SHIFT, 3) != BRONZECORE_RELAXED ||
        !BRONZECORE_GET(active, BRONZECORE_RESTORE_SHIFT, 3))
        return false;
    const auto lower = [](char c) { return lowerAscii(static_cast<unsigned char>(c)); };
    if (keys.size() < 3)
        return false;
    const auto last = lower(keys.back());
    const auto stopSize = last == 'h' && lower(keys[keys.size() - 2]) == 'c' ? 2u : 1u;
    if ((stopSize == 1 && last != 'c' && last != 'p' && last != 't') ||
        keys.size() < stopSize + 2)
        return false;
    const auto vowel = lower(keys[keys.size() - stopSize - 1]);
    if (lower(keys[keys.size() - stopSize - 2]) != vowel ||
        !doublesToCircumflex(e.keymap(), vowel))
        return false;
    // E.g. boot can still become bốt on the next key. Only at commit,
    // restore raw if the sole circumflex leaves an untoned checked coda.
    const auto strict = static_cast<BronzeCoreConfig>(
        (active & ~(3u << BRONZECORE_SPELL_SHIFT)) |
        BRONZECORE_CFG(BRONZECORE_STRICT, BRONZECORE_SPELL_SHIFT));
    return !bronzecore_valid_lexicon(&state, strict, &lexicon);
}
} // namespace

bool finish(const TdEngine& e, const TdContext& c, string_view rawText,
            bool automatic, bool explicitMacro, TdPlan& p, std::string* encoded) {
    if (rawText.empty())
        return false;
    if (!explicitMacro && e.lexicon->word(rawText) == Word::KeepRaw)
        return append(p, rawText);

    const auto codec = c.codec;
    const auto& state = c.core;
    WordBuffer scratch{};
    const auto cfg = static_cast<BronzeCoreConfig>(c.typing.cfg & ~(3U << BRONZECORE_RESTORE_SHIFT));
    const bool nfd = outputNfd(codec, e.nfd);
    if (explicitMacro) {
        for (const auto& entries : e.lexicon->explicitCore()) {
            if (entries.empty())
                continue;
            auto trial = state;
            BronzeCoreLexicon view{entries.data(), entries.size(), nullptr, 0, nullptr};
            const auto map = e.keymap();
            const auto result = bronzecore_edit_lexicon(&trial, &map, cfg, BRONZECORE_MACRO_TRIGGER,
                                                        &view, scratch.data(), nfd);
            if (result.expanded)
                return result.delta.insert_bytes <= maxExpansion &&
                       append(p, {result.text, result.delta.insert_bytes});
        }
        // Raw-view/imported words may not be eligible for the core's macro
        // hook. Preserve explicit expansion semantics for those cases.
        WordBuffer nfc{};
        const auto* fallback =
            explicitExpansion(*e.lexicon, rawText, nfcCandidate(state, c.typing.cfg, nfc));
        return fallback && fallback->size() <= maxExpansion && append(p, *fallback);
    }

    auto lex =
        e.lexicon->core(e.dictionary ? &e.dictionary->index : nullptr, automatic && c.typing.macrosAuto);
    auto result = bronzecore_commit_lexicon(&state, c.typing.cfg, &lex, scratch.data(), nfd);
    if (result.expanded && result.bytes > maxExpansion) {
        lex.macro_count = 0;
        result = bronzecore_commit_lexicon(&state, c.typing.cfg, &lex, scratch.data(), nfd);
    } else if (!result.expanded && automatic && c.typing.macrosAuto && (state.raw_view || state.seed_n)) {
        const auto* fallback = e.lexicon->automatic(rawText);
        if (fallback && fallback->size() <= maxExpansion)
            return append(p, *fallback);
    }
    const string_view text(result.text, result.bytes);
    if (!result.expanded && text != rawText && restoreUntonedStop(e, c.typing.cfg, state, rawText, lex))
        return append(p, rawText);
    if (encoded && !result.expanded && !text.empty()) {
        // If the lexicon chose the composed form, keep that decision even
        // when default spelling restoration would have returned raw keys.
        (void)encodeCommit(codec, state, text == rawText ? c.typing.cfg : cfg, *encoded, maxExpansion);
    }
    return append(p, text);
}

static std::vector<std::string> suggestions(const TdEngine& e, const TdContext& c) {
    if (!c.typing.suggestions || !e.suggestionIndex)
        return {};
    WordBuffer nfc{};
    return e.suggestionIndex->alternatives(nfcCandidate(c.core, c.typing.cfg, nfc), c.typing.cfg);
}
void fillSuggestions(const TdEngine& e, const TdContext& c, TdPlan& p) {
    for (const auto& s : suggestions(e, c)) {
        if (s.empty() || s.size() + 1 > sizeof p.suggestions - p.suggestions_len)
            break;
        std::memcpy(p.suggestions + p.suggestions_len, s.data(), s.size());
        p.suggestions_len += static_cast<uint32_t>(s.size());
        p.suggestions[p.suggestions_len++] = '\n';
    }
}

namespace {
string_view restoreBaseline(const TdEngine& e, const TdContext& c, WordBuffer& buffer) {
    auto trial = c.core;
    if (bronzecore_restore(&trial, 1)) {
        auto encoder = BRONZECORE_ENCODER_UTF8;
        if (outputNfd(c.codec, e.nfd))
            encoder.options |= BRONZECORE_ENCODER_NFD;
        const auto result =
            bronzecore_render(&trial, c.typing.cfg, &encoder, buffer.data(), buffer.size());
        if (result.status == BRONZECORE_OUTPUT_OK)
            return {buffer.data(), result.bytes};
    }
    return raw(c.core, buffer);
}

bool finishAction(const TdEngine& e, const TdContext& c, uint32_t key, string_view rawText,
                  TdPlan& final) {
    if (key == TD_RAW) {
        WordBuffer buffer{};
        return append(final, restoreBaseline(e, c, buffer));
    }
    if (key == TD_MACRO)
        return finish(e, c, rawText, false, true, final);
    if (key >= TD_SUGGEST_1 && key < TD_SUGGEST_END) {
        const auto candidates = suggestions(e, c);
        const auto index = key - TD_SUGGEST_1;
        return index < candidates.size() && append(final, candidates[index]);
    }
    return false;
}
} // namespace

bool restorePreeditStep(const TdEngine& e, TdContext& c, uint32_t key, TdPlan& plan) {
    using State = TdContext::RawPreedit;
    if (key == TD_RAW_ESCAPE) {
        if (c.rawPreedit == State::Armed) {
            cancelWord(c, Lane::Preedit, std::nullopt, plan);
            return true;
        }
        if (c.owned.empty())
            return true;
        if (c.rawPreedit == State::Off) {
            WordBuffer buffer{};
            const auto rawText = e.autoSegment && !c.outputEdited
                                     ? string_view(c.segment.keys, c.segment.count)
                                     : restoreBaseline(e, c, buffer);
            if (!c.outputEdited && !rawText.empty()) {
                std::string projected;
                const std::string shown(projectCodec(c.codec, rawText, projected, sizeof plan.preedit));
                if (!shown.empty())
                    setOwned(c, Lane::Preedit, shown, key, plan);
            }
        }
        c.rawPreedit = State::Armed;
        plan.consume = 1;
        preedit(plan, c.owned);
        return true;
    }
    if (c.rawPreedit == State::Off)
        return false;
    if (key == TD_ESCAPE) {
        cancelWord(c, Lane::Preedit, std::nullopt, plan);
        return true;
    }
    if (key == TD_MACRO || (key >= TD_SUGGEST_1 && key < TD_SUGGEST_END)) {
        preedit(plan, c.owned);
        return true;
    }
    if (key == 8 || (!nonWord(key) && c.owned.size() < sizeof plan.preedit)) {
        auto shown = c.owned;
        if (key == 8) {
            auto position = shown.size();
            if (position) {
                do {
                    --position;
                } while (position && continuation(shown[position]));
                shown.resize(position);
            }
        } else {
            shown.push_back(static_cast<char>(key));
        }
        c.rawPreedit = shown.empty() ? State::Off : State::Editing;
        plan.consume = 1;
        setOwned(c, Lane::Preedit, shown, key, plan);
        preedit(plan, shown);
        if (shown.empty()) {
            c.core = {};
            c.segment = {};
            c.outputEdited = false;
            c.editedPrefix.clear();
        }
        return true;
    }
    append(plan, c.owned);
    if (key == TD_RAW)
        plan.consume = 1;
    literalCommit(Lane::Preedit, key, plan, plan);
    c.core = {};
    c.segment = {};
    c.rawPreedit = State::Off;
    c.outputEdited = false;
    c.editedPrefix.clear();
    setOwned(c, Lane::Preedit, {}, key, plan);
    if (!nonWord(key))
        c.literal = true;
    return true;
}

void wordStep(const TdEngine& e, TdContext& c, Lane lane, const std::optional<Snapshot>& snap,
              uint32_t key, TdPlan& plan) {
    WordBuffer rawBuffer{};
    const auto rawText = raw(c.core, rawBuffer);
    const bool active = !rawText.empty() || c.outputEdited;
    if (key == TD_ESCAPE) {
        cancelWord(c, lane, snap, plan);
        return;
    }
    if (!active && (key == 0 || key == 8 || key >= TD_RAW))
        return;
    auto fresh = c.core;
    const bool attempt = key == 8 || printable(key);
    const bool preserveRendered = key == TD_SETTLE && (lane != Lane::Preedit || c.outputEdited);
    TdPlan final{};
    std::string directCommit;
    auto keepEditedPrefix = c.outputEdited;
    const auto feed = [&](BronzeCore& value) {
        const auto keyConfig =
            c.outputEdited
                ? static_cast<BronzeCoreConfig>(c.typing.cfg & ~(3u << BRONZECORE_RESTORE_SHIFT))
                : c.typing.cfg;
        return e.feed(value, keyConfig, key);
    };
    if (attempt && feed(fresh)) {
        plan.consume = 1;
    } else if (key >= TD_RAW && key != TD_SETTLE) {
        if (c.outputEdited) {
            if (lane == Lane::Preedit)
                preedit(plan, c.owned);
            return;
        }
        if (!finishAction(e, c, key, rawText, final)) {
            if (lane == Lane::Preedit)
                preedit(plan, c.owned);
            fillSuggestions(e, c, plan);
            return;
        }
        plan.consume = 1;
        fresh = {};
    } else {
        if (active && (preserveRendered || c.outputEdited))
            append(final, c.owned);
        else if (active)
            finish(e, c, rawText, printable(key) && nonWord(key), false, final,
                   &directCommit);
        fresh = {};
        keepEditedPrefix = false;
        if (key != 8 && attempt && e.feed(fresh, c.typing.cfg, key))
            plan.consume = 1;
    }
    WordBuffer shownBuffer{};
    std::string shownStorage, finalStorage;
    const auto renderCfg =
        keepEditedPrefix ? static_cast<BronzeCoreConfig>(c.typing.cfg & ~(3u << BRONZECORE_RESTORE_SHIFT))
                         : c.typing.cfg;
    const auto nextRaw = lane == Lane::Preedit && !keepEditedPrefix && e.lexicon->hasKeepRaw()
                             ? raw(fresh, shownBuffer)
                             : string_view{};
    const bool keepRaw = e.lexicon->keepRawPrefix(nextRaw);
    auto shown = keepRaw
                     ? projectCodec(c.codec, nextRaw, shownStorage, sizeof plan.preedit)
                     : renderCodec(c.codec, e.nfd, fresh, renderCfg, shownBuffer, shownStorage,
                                   sizeof plan.preedit);
    std::string withPrefix;
    if (keepEditedPrefix && !c.editedPrefix.empty()) {
        withPrefix = c.editedPrefix;
        withPrefix.append(shown);
        shown = withPrefix;
    }
    const auto wordBytes = final.commit_len;
    if (!literalCommit(lane, key, final, plan))
        return;
    const string_view finalWord(final.commit, final.commit_len);
    const size_t limit = sizeof plan.commit - shown.size();
    string_view output = finalWord;
    if (!preserveRendered) {
        if (!directCommit.empty() && directCommit.size() <= limit) {
            std::string suffixStorage;
            const auto suffix = projectCodec(c.codec, finalWord.substr(wordBytes), suffixStorage,
                                             limit - directCommit.size());
            if (suffix.size() <= limit - directCommit.size()) {
                directCommit.append(suffix);
                output = directCommit;
            } else {
                output = projectCodec(c.codec, finalWord, finalStorage, limit);
            }
        } else {
            output = projectCodec(c.codec, finalWord, finalStorage, limit);
        }
    }
    if (!ownedPlan(c, lane, snap, output, shown, e.nfd, plan))
        return;
    c.core = fresh;
    c.outputEdited = keepEditedPrefix;
    if (!keepEditedPrefix) {
        c.editedPrefix.clear();
        c.reopened.clear();
    }
    setOwned(c, lane, shown, key, plan);
    fillSuggestions(e, c, plan);
}

} // namespace td
