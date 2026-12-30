/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "codec.hpp"
#include "keymap.hpp"
#include "lexicon.hpp"
#include "profiles.hpp"
#include "snapshot.hpp"
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace td {
struct Dictionary;
class SuggestionIndex;
} // namespace td

struct TdTyping {
    BronzeCoreConfig cfg{};
    bool macrosAuto{true}, suggestions{};
    bool operator==(const TdTyping&) const = default;
};

struct TdContext {
    TdTyping typing;
    BronzeCore core{};
    BronzeCoreSegmentState segment{};
    enum class RawPreedit { Off, Armed, Editing };
    RawPreedit rawPreedit{RawPreedit::Off};
    std::optional<td::Lane> lane;
    td::Codec codec{};
#if TD_WITH_DIRECT
    bool literal{}, outputEdited{}, graphemeErase{};
#else
    bool literal{}, outputEdited{};
#endif
    uint64_t epoch{};
    uint32_t cursor{};
    std::string expected, owned, app;
    std::string editedPrefix;
    std::string reopened;
    std::optional<uint64_t> completionAfter;
    struct ColdStart {
        std::string keys;
        uint64_t afterRevision = 0;
        struct Anchor {
            std::string before, after;
        };
        std::optional<Anchor> anchor;
    };
    std::optional<ColdStart> cold;
    struct Echo {
        size_t start{}, end{}, suffix{};
        uint32_t originalCursor{};
        uint64_t originalRevision{};
        // Needed only for deletions. For insertion-only edits, the original
        // state is the empty insertion prefix of the expected state.
        std::string beforeDelete;
        bool positioned = false;
        std::optional<uint32_t> selectedAnchor = std::nullopt;
    };
    std::optional<Echo> echo;

    void clear();
    void appChanged(const TdFrame& f);
    std::optional<std::string_view> matchedOwned(const td::Snapshot& s) const;
    bool matches(const td::Snapshot& s) const { return matchedOwned(s).has_value(); }
    bool syncSurroundingEdit(const td::Snapshot& s);
    bool matchesEarlierEcho(const td::Snapshot& s) const;
    void confirmEcho();
};

struct TdEngine {
    BronzeCoreConfig cfg{};
#if TD_WITH_DIRECT
    uint8_t map{}, mode{}, codec{}, fallback{1};
#else
    uint8_t map{}, mode{}, codec{};
#endif
    bool macrosAuto{true};
    bool nfd{}, suggestions{}, autoSegment{};
    std::shared_ptr<const td::Dictionary> dictionary;
    std::shared_ptr<const td::SuggestionIndex> suggestionIndex;
    uint64_t epoch{1};
    td::AppProfiles profiles;
    std::shared_ptr<const td::Lexicon> lexicon{std::make_shared<td::Lexicon>()};
    std::shared_ptr<const td::KeyIndex> indexed;
    std::bitset<128> clearTone{td::clearToneKeys(td::builtinMap(0))};
    std::string lexiconWire, error;

    BronzeCoreKeymap keymap() const;
    int feed(BronzeCore&, BronzeCoreConfig, uint32_t) const;
    TdTyping typingFor(std::string_view app) const;
    uint8_t requested(const TdFrame& f) const;
#if TD_WITH_DIRECT
    uint8_t requestedFallback(const TdFrame&) const;
    bool graphemeErase(const TdFrame&) const;
#endif
    bool wantsSurrounding(const TdFrame&) const;
    td::Codec outputCodec(const TdFrame& f) const;
    td::Lane delivery(const TdContext& c, const TdFrame& f) const;
};

namespace td {
TdEngine configure(const TdEngine&, const TdConfig&);
void step(const TdEngine&, TdContext&, const TdFrame&, uint32_t key, TdPlan&);
} // namespace td
