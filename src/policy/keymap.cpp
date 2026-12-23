// SPDX-License-Identifier: GPL-3.0-or-later
#include "keymap.hpp"
#include "plan.hpp"
#include "text.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <span>
#include <stdexcept>
#include <string>

namespace td {
namespace {
std::vector<BronzeCoreRule> mergeMaps(std::span<const BronzeCoreKeymap> maps) {
    size_t capacity = 0;
    for (auto map : maps)
        capacity += map.count;
    std::vector<BronzeCoreRule> merged(capacity), conflicts(capacity);
    const auto result = bronzecore_merge_rules(maps.data(), maps.size(), merged.data(),
                                              merged.size(), conflicts.data(), conflicts.size());
    if (result.status != BRONZECORE_MERGE_OK || result.conflict_count)
        throw std::runtime_error("invalid combined keymap");
    merged.resize(result.merged_count);
    return merged;
}
} // namespace

BronzeCoreKeymap builtinMap(uint8_t index) {
    static const std::array<BronzeCoreKeymap, 3> maps = {BRONZECORE_TELEX, BRONZECORE_VNI,
                                                         BRONZECORE_VIQR};
    if (index < maps.size())
        return maps[index];
    if (index == mapTelexVni) {
        static const auto combined = mergeMaps(std::span(maps).first<2>());
        return {combined.data(), combined.size()};
    }
    static const auto combined = mergeMaps(maps);
    return {combined.data(), combined.size()};
}
KeyIndex::KeyIndex(std::vector<BronzeCoreRule> source) : rules(std::move(source)) {
    std::stable_sort(rules.begin(), rules.end(),
                     [](auto a, auto b) { return (a & 255) < (b & 255); });
    const BronzeCoreKeymap map{rules.data(), rules.size()};
    if (!bronzecore_index(&index, &map))
        throw std::invalid_argument("Key map cannot be indexed");
}

std::vector<BronzeCoreRule> customRules(string_view text) {
    std::vector<BronzeCoreRule> rules;
    constexpr string_view separators = ", \t\v\f\r\n";
    while (true) {
        const auto start = text.find_first_not_of(separators);
        if (start == text.npos)
            break;
        text.remove_prefix(start);
        const auto end = text.find_first_of(separators);
        const auto word = text.substr(0, end);
        BronzeCoreRule rule{};
        const auto parse = std::from_chars(word.data(), word.data() + word.size(), rule, 16);
        const auto key = rule & 0xff;
        const auto from = (rule >> 8) & 15;
        const auto to = rule >> 12;
        if (word.size() != 4 || parse.ec != std::errc{} || parse.ptr != word.data() + 4 ||
            !printable(key) || (key >= 'A' && key <= 'Z') ||
            (from == 0 ? to > 5 : from == 15 || to < 1 || to > 13)) {
            throw std::invalid_argument("Invalid custom rule");
        }
        if (rules.size() == 255) {
            throw std::invalid_argument("Custom map supports up to 255 rules");
        }
        rules.push_back(rule);
        text.remove_prefix(word.size());
    }
    std::stable_sort(rules.begin(), rules.end(),
                     [](auto a, auto b) { return (a & 255) < (b & 255); });
    return rules;
}

} // namespace td
