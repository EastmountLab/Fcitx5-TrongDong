// SPDX-License-Identifier: GPL-3.0-or-later
#include "state.hpp"
#include "canonical.hpp"
#include "keymap.hpp"
#include "text.hpp"

void TdContext::clear() {
    core = {};
    segment = {};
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

int TdEngine::feed(BronzeCore& state, BronzeCoreConfig config, uint32_t key) const {
    if (indexed)
        return bronzecore_key_indexed(&state, &indexed->index, config, key);
    const auto rules = keymap();
    return bronzecore_key(&state, &rules, config, key);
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

#if TD_WITH_EBPF
uint8_t TdEngine::requestedFallback(const TdFrame& f) const {
    if (const auto it = profiles.find(td::application(f));
        it != profiles.end() && it->second.fallback)
        return *it->second.fallback;
    return fallback;
}

bool TdEngine::graphemeErase(const TdFrame& f) const {
    if (const auto it = profiles.find(td::application(f));
        it != profiles.end() && it->second.erase)
        return *it->second.erase == 1U;
    return true;
}
#endif

bool TdEngine::wantsSurrounding(const TdFrame& f) const {
#if TD_WITH_EBPF
    const auto mode = requested(f);
    return mode == 1 ||
           (mode == 2 && (f.flags & TD_DAEMON_UNAVAILABLE) && requestedFallback(f) == 2);
#else
    return requested(f) == 1;
#endif
}

td::Lane TdEngine::delivery(const TdContext& c, const TdFrame& f) const {
    if (!td::focused(f))
        return td::Lane::Pass;
#if TD_WITH_EBPF
    if (c.lane && !(c.lane == td::Lane::Ebpf && (f.flags & TD_DAEMON_UNAVAILABLE)))
#else
    if (c.lane)
#endif
        return *c.lane;
    switch (requested(f)) {
    case 0:
        return td::hasPreedit(f) ? td::Lane::Preedit : td::Lane::Pass;
    case 1:
        return td::snapshot(f) ? td::Lane::Surrounding : td::Lane::Pass;
#if TD_WITH_EBPF
    case 2:
        if (!(f.flags & TD_DAEMON_UNAVAILABLE))
            return td::Lane::Ebpf;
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
