/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "dedicated_keys.hpp"
#if TD_WITH_EBPF
#include <algorithm>
#include <array>
#include <stdexcept>
#include <string_view>
#include <unordered_set>

namespace td::config {
namespace {
constexpr std::array<std::string_view, 20> names{
    "",     "FK01", "FK02", "FK03", "FK04", "FK05", "FK06", "FK07", "FK08", "FK09",
    "FK10", "FK11", "FK12", "MUTE", "VOL-", "VOL+", "I171", "I172", "I173", "I174"};
static_assert(names.size() == static_cast<size_t>(DedicatedKey::Stop) + 1);
} // namespace

std::vector<DedicatedKeyRow> dedicatedKeyRows(const std::vector<std::string>& keys) {
    std::vector<DedicatedKeyRow> rows;
    for (const auto& name : keys) {
        auto& row = rows.emplace_back();
        const auto found = std::ranges::find(names, name);
        if (found == names.end() || found == names.begin())
            row.customName.setValue(name);
        else
            row.key.setValue(static_cast<DedicatedKey>(found - names.begin()));
    }
    return rows;
}

std::vector<std::string> dedicatedKeyNames(const std::vector<DedicatedKeyRow>& rows) {
    std::vector<std::string> result;
    std::unordered_set<std::string> seen;
    for (const auto& row : rows) {
        const auto key = *row.key;
        std::string_view name = key == DedicatedKey::Manual ? std::string_view(*row.customName)
                                                            : names[static_cast<size_t>(key)];
        if (name.empty() || name.size() > 31 || std::ranges::any_of(name, [](unsigned char c) {
                return c < 33 || c > 126 || c == '<' || c == '>';
            }))
            throw std::invalid_argument("Invalid XKB key name");
        if (seen.emplace(name).second)
            result.emplace_back(name);
    }
    return result;
}
} // namespace td::config
#endif
