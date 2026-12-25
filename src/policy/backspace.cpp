/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "backspace.hpp"
#include "plan.hpp"
#include <utility>

namespace td {
namespace {
size_t eraseStart(string_view text) {
    auto offset = text.size();
    do {
        --offset;
    } while (offset && continuation(text[offset]));
    return offset;
}

struct VisibleSeed {
    BronzeCore core{};
    std::string prefix;
};

VisibleSeed seedVisibleSuffix(const TdEngine& engine, Codec codec, const std::string& visible) {
    const auto cfg = static_cast<BronzeCoreConfig>(engine.cfg & ~(3u << BRONZECORE_RESTORE_SHIFT));
    WordBuffer buffer{};
    std::string storage;
    // Import can represent at most one 32-letter composition.
    const auto start = visible.size() > BRONZECORE_OUTPUT_CAPACITY
                           ? visible.size() - BRONZECORE_OUTPUT_CAPACITY
                           : 0;
    for (size_t i = start; i < visible.size(); ++i) {
        if (continuation(visible[i]))
            continue;
        BronzeCore candidate{};
        if (!bronzecore_import(&candidate, cfg, visible.c_str() + i))
            continue;
        if (renderCodec(codec, engine.nfd, candidate, cfg, buffer, storage, sizeof buffer) !=
            string_view(visible).substr(i))
            continue;
        return {candidate, visible.substr(0, i)};
    }
    return {{}, visible};
}
} // namespace

bool planOutputBackspace(const TdEngine& engine, TdContext& context, Lane lane,
                         const std::optional<Snapshot>& snapshot, TdPlan& plan) {
    if (!BRONZECORE_GET(engine.cfg, BRONZECORE_BACKSPACE_SHIFT, 1) || context.owned.empty())
        return false;
    if (context.codec != Codec::Unicode && context.codec != Codec::UnicodeNfd)
        return false; // Legacy displays use logical letters, not transport code units.

    std::string visible = context.owned.substr(0, eraseStart(context.owned));
    auto edited = seedVisibleSuffix(engine, context.codec, visible);
    // A pure deletion can remove one NFD scalar without re-sending its base letter.
    const bool planned = ownedPlan(context, lane, snapshot, {}, visible, false, plan);
    if (!planned)
        return true;
    context.core = edited.core;
    context.segment = {};
    context.editedPrefix = std::move(edited.prefix);
    context.outputEdited = !visible.empty();
    plan.consume = 1;
    setOwned(context, lane, visible, 8, plan);
    return true;
}
} // namespace td
