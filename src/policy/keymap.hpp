// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "bronzecore.h"
#include <cstdint>
#include <string_view>
#include <vector>

namespace td {
inline constexpr uint8_t mapTelexVni = 3;
inline constexpr uint8_t mapTelexVniViqr = 4;
inline constexpr uint8_t mapCustom = 5;
BronzeCoreKeymap builtinMap(uint8_t);
struct KeyIndex {
    explicit KeyIndex(std::vector<BronzeCoreRule>);
    KeyIndex(const KeyIndex&) = delete;
    KeyIndex& operator=(const KeyIndex&) = delete;
    std::vector<BronzeCoreRule> rules;
    BronzeCoreKeyIndex index{};
};
std::vector<BronzeCoreRule> customRules(std::string_view);

} // namespace td
