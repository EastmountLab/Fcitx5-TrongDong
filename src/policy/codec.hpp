/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include "bronzecore.h"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace td {
enum class Codec : uint8_t {
    Unicode,
    Tcvn3,
    VniWindows,
    UnicodeNfd,
    Viqr,
    Viscii,
    Windows1258,
    Vps,
    Bkhcm1,
    Bkhcm2,
    VietwareFull,
    VietwareX,
    NcrDecimal,
    NcrHex,
    CUnicode,
    CUtf8Octal
};
inline constexpr std::array<std::string_view, 16> codecNames{
    "Unicode",      "TCVN3",   "VNI Windows",      "Unicode NFD",   "VIQR",          "VISCII",
    "Windows 1258", "VPS",     "BKHCM 1",          "BKHCM 2",       "Vietware Full", "Vietware X",
    "NCR Decimal",  "NCR Hex", "C Unicode Escape", "C UTF-8 Octal",
};

inline constexpr bool outputNfd(Codec codec, bool unicodeNfd) {
    return codec == Codec::UnicodeNfd || (codec == Codec::Unicode && unicodeNfd);
}

using WordBuffer = std::array<char, BRONZECORE_OUTPUT_CAPACITY>;
std::string_view renderCodec(Codec codec, bool unicodeNfd, const BronzeCore& core,
                             BronzeCoreConfig cfg, WordBuffer& utf8, std::string& output,
                             size_t limit);
bool encodeCommit(Codec, const BronzeCore&, BronzeCoreConfig, std::string&, size_t limit);
std::string_view projectCodec(Codec codec, std::string_view text, std::string& output,
                              size_t limit);
} // namespace td
