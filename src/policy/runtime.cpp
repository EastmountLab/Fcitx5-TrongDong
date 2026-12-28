/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "completion.hpp"
#include "dictionary.hpp"
#include "state.hpp"
#include <algorithm>
#include <stdexcept>
#include <utility>

TdEngine* td_engine_new() { return new TdEngine; }
void td_engine_free(TdEngine* engine) { delete engine; }
int td_engine_configure(TdEngine* engine, const TdConfig* config) {
    if (!engine || !config)
        return 0;
    try {
        *engine = td::configure(*engine, *config);
        return 1;
    } catch (const std::exception& error) {
        engine->error = error.what();
        return 0;
    }
}
static TdBytes span(const std::string& value) { return {value.data(), value.size()}; }
TdBytes td_engine_error(const TdEngine* e) { return e ? span(e->error) : TdBytes{}; }
const td::AppProfiles& td::appProfiles(const TdEngine& e) { return e.profiles; }
std::span<const BronzeCoreDictionaryEntry> td::dictionaryEntries(const TdEngine& e) {
    if (!e.dictionary)
        return {};
    return {e.dictionary->index.entries, e.dictionary->index.count};
}
#if TD_WITH_EBPF
bool td::ebpfConfigured(const TdEngine& e) {
    constexpr uint8_t ebpfMode = 2;
    if (e.mode == ebpfMode)
        return true;
    for (const auto& entry : e.profiles) {
        if (entry.second.mode == ebpfMode)
            return true;
    }
    return false;
}
#endif
TdBytes td_engine_lexicon(const TdEngine* e) { return e ? span(e->lexiconWire) : TdBytes{}; }
bool td_allows_private_input(const TdEngine* e, TdBytes app) {
    if (!e || (app.len && !app.data))
        return false;
    const std::string_view name = app.len ? std::string_view(app.data, app.len) : std::string_view{};
    const auto it = e->profiles.find(name);
    return it == e->profiles.end() ? e->allowPrivateInput
                                   : it->second.allowPrivateInput.value_or(e->allowPrivateInput) != 0;
}
TdContext* td_context_new() { return new TdContext; }
void td_context_free(TdContext* c) { delete c; }
void td_context_reset(TdContext* c) {
    if (c)
        c->clear();
}

uint8_t td_mode(const TdEngine* e, const TdContext*, const TdFrame* f) {
    return e && f ? e->requested(*f) : 0;
}
uint8_t td_lane(const TdEngine* e, const TdContext* c, const TdFrame* f) {
    return static_cast<uint8_t>(e && c && f ? e->delivery(*c, *f) : td::Lane::Pass);
}
int td_choose_mode(TdEngine* e, TdContext*, const TdFrame* f, uint8_t mode) {
    if (!e || !f || !td::focused(*f))
        return 0;
    if (mode == TD_MODE_CYCLE)
        mode = static_cast<uint8_t>((e->requested(*f) + 1) % td::modes.size());
    const bool inherit = mode == TD_MODE_INHERIT;
    if (!inherit && mode >= td::modes.size())
        return 0;
    const auto name = td::application(*f);
    if (!name.empty()) {
        td::updateAppProfile(e->profiles, name, false,
                             inherit ? std::nullopt : std::optional{mode});
    } else if (!inherit) {
        e->mode = mode;
    } else {
        return 0;
    }
    return 1;
}
uint8_t td_codec(const TdEngine* e, const TdFrame* f) {
    return e && f ? static_cast<uint8_t>(e->outputCodec(*f)) : 0;
}
int td_choose_codec(TdEngine* e, const TdFrame* f, uint8_t codec) {
    if (!e || !f || !td::focused(*f) || codec > td::codecNames.size())
        return 0;
    const auto name = td::application(*f);
    const bool inherit = codec == td::codecNames.size();
    if (!name.empty()) {
        td::updateAppProfile(e->profiles, name, true,
                             inherit ? std::nullopt : std::optional{codec});
    } else if (!inherit) {
        e->codec = codec;
    } else {
        return 0;
    }
    return 1;
}
TdEchoState td_echo_state(const TdEngine* e, const TdContext* c, const TdFrame* f) {
    if (!e || !c || !f || !td::focused(*f) || c->epoch != e->epoch || c->app != td::application(*f) ||
        c->typing != e->typingFor(c->app))
        return TdEchoState::Conflict;
    if (!c->echo)
        return TdEchoState::Ready;
    const auto snap = td::snapshot(*f);
    if (snap && c->matches(*snap))
        return TdEchoState::Ready;
    if (td::completionSnapshot(*c, *f))
        return TdEchoState::Ready;
    const bool earlier = td::earlierCompletion(*c, *f) ||
                         (snap ? c->matchesEarlierEcho(*snap) : !(f->flags & TD_SURROUNDING));
    return earlier ? TdEchoState::Waiting : TdEchoState::Conflict;
}
bool td_defer_pending_reset(const TdEngine* e, const TdContext* c, const TdFrame* f) {
    // A reset between delete and commit echoes is not permission to replace.
    return c && c->echo && (!c->lane || c->lane == td::Lane::Surrounding) &&
           td_echo_state(e, c, f) == TdEchoState::Waiting;
}
void td_observe(const TdEngine*, TdContext* c, const TdFrame* f) {
    if (!c || !f)
        return;
    if (!td::focused(*f)) {
        c->clear();
        return;
    }
    c->appChanged(*f);
    const auto snap = td::snapshot(*f);
    if (c->echo && snap && c->matches(*snap)) {
        c->confirmEcho();
    }
}
int td_step_bridge(TdEngine* e, TdContext* c, const TdFrame* f, uint32_t key, TdPlan* result) {
    if (!e || !c || !f || !result)
        return 0;
    *result = {};
    td::step(*e, *c, *f, key, *result);
    return 1;
}
