/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include "../codec-id.hpp"
#include "bronzecore.h"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace td {
inline constexpr bool outputNfd(Codec codec, bool unicodeNfd) {
    return codec == Codec::UnicodeNfd || (codec == Codec::Unicode && unicodeNfd);
}

using WordBuffer = std::array<char, BRONZECORE_OUTPUT_CAPACITY>;
uint32_t codecByteCodepoint(unsigned char byte);
const BronzeCoreEncoder* codecEncoder(Codec codec);
std::span<const uint32_t> codecInventory(Codec codec);
int codecInventoryIndex(Codec codec, uint32_t codepoint);
std::string_view renderCodec(Codec codec, bool unicodeNfd, const BronzeCore& core,
                             BronzeCoreConfig cfg, WordBuffer& utf8, std::string& output,
                             size_t limit);
bool encodeCommit(Codec, const BronzeCore&, BronzeCoreConfig, std::string&, size_t limit);
std::string_view projectCodec(Codec codec, std::string_view text, std::string& output,
                              size_t limit);
} // namespace td
