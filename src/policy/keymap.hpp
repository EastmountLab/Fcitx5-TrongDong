/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "bronzecore.h"
#include <bitset>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace td {
inline constexpr uint8_t mapTelexVni = 3;
inline constexpr uint8_t mapTelexVniViqr = 4;
inline constexpr uint8_t mapCustom = 5;
inline constexpr uint8_t mapTelex = 6;
BronzeCoreKeymap builtinMap(uint8_t);
constexpr unsigned lowerAscii(unsigned key) {
    return key - 'A' < 26 ? key + 32 : key;
}
std::optional<unsigned> toneRule(BronzeCoreKeymap, unsigned key);
std::bitset<128> clearToneKeys(BronzeCoreKeymap);
bool doublesToCircumflex(BronzeCoreKeymap, unsigned key);
struct KeyIndex {
    explicit KeyIndex(std::vector<BronzeCoreRule>);
    KeyIndex(const KeyIndex&) = delete;
    KeyIndex& operator=(const KeyIndex&) = delete;
    std::vector<BronzeCoreRule> rules;
    BronzeCoreKeyIndex index{};
};
std::vector<BronzeCoreRule> customRules(std::string_view);

} // namespace td
