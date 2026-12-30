/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "ebpf/fd-protocol.h"
#include "ebpf/policy.hpp"
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace td {
/* Per-app keymap mode and output codec selection.  Kept separate from the
 * fd source so the selection rules can be tested without the daemon. */
struct KeymapPolicy {
    uint32_t keymapDefault = TD_EBPF_KEYMAP_VARIANT_AUTO;
    uint32_t codecDefault = TD_CODEC_UNICODE;
    std::map<std::string, uint8_t, std::less<>> keymapApps;
    std::map<std::string, uint8_t, std::less<>> codecApps;

    bool update(uint32_t defaultMode, uint32_t defaultCodec,
                const std::vector<AppKeymapPolicy>& apps) {
        std::map<std::string, uint8_t, std::less<>> nextKeymap;
        std::map<std::string, uint8_t, std::less<>> nextCodec;
        for (const auto& entry : apps) {
            if (entry.app.empty())
                continue;
            if (entry.keymap != TD_EBPF_KEYMAP_UNSET && entry.keymap < TD_EBPF_KEYMAP_VARIANT_COUNT)
                nextKeymap[entry.app] = entry.keymap;
            if (entry.codec != TD_EBPF_CODEC_UNSET && entry.codec < TD_CODEC_COUNT)
                nextCodec[entry.app] = entry.codec;
        }
        if (defaultMode >= TD_EBPF_KEYMAP_VARIANT_COUNT)
            defaultMode = TD_EBPF_KEYMAP_VARIANT_AUTO;
        if (defaultCodec >= TD_CODEC_COUNT)
            defaultCodec = TD_CODEC_UNICODE;
        if (keymapDefault == defaultMode && codecDefault == defaultCodec &&
            keymapApps == nextKeymap && codecApps == nextCodec)
            return false;
        keymapDefault = defaultMode;
        codecDefault = defaultCodec;
        keymapApps = std::move(nextKeymap);
        codecApps = std::move(nextCodec);
        return true;
    }

    std::pair<uint8_t, uint8_t> select(std::string_view app) const {
        uint8_t mode = static_cast<uint8_t>(keymapDefault);
        if (const auto it = keymapApps.find(app); it != keymapApps.end())
            mode = it->second;
        uint8_t codec = static_cast<uint8_t>(codecDefault);
        if (const auto it = codecApps.find(app); it != codecApps.end())
            codec = it->second;
        return {mode, codec};
    }
};
} // namespace td
