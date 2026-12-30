/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "codec-id.h"
#include <array>
#include <cstdint>
#include <string_view>

namespace td {
enum class Codec : uint8_t {
    Unicode = TD_CODEC_UNICODE,
    Tcvn3 = TD_CODEC_TCVN3,
    VniWindows = TD_CODEC_VNI_WINDOWS,
    UnicodeNfd = TD_CODEC_UNICODE_NFD,
    Viqr = TD_CODEC_VIQR,
    Viscii = TD_CODEC_VISCII,
    Windows1258 = TD_CODEC_WINDOWS_1258,
    Vps = TD_CODEC_VPS,
    Bkhcm1 = TD_CODEC_BKHCM1,
    Bkhcm2 = TD_CODEC_BKHCM2,
    VietwareFull = TD_CODEC_VIETWARE_FULL,
    VietwareX = TD_CODEC_VIETWARE_X,
    NcrDecimal = TD_CODEC_NCR_DECIMAL,
    NcrHex = TD_CODEC_NCR_HEX,
    CUnicode = TD_CODEC_C_UNICODE,
    CUtf8Octal = TD_CODEC_C_UTF8_OCTAL,
};
inline constexpr std::array<std::string_view, TD_CODEC_COUNT> codecNames{
    "Unicode",      "TCVN3",   "VNI Windows",      "Unicode NFD",   "VIQR",          "VISCII",
    "Windows 1258", "VPS",     "BKHCM 1",          "BKHCM 2",       "Vietware Full", "Vietware X",
    "NCR Decimal",  "NCR Hex", "C Unicode Escape", "C UTF-8 Octal",
};
static_assert(static_cast<uint8_t>(Codec::CUtf8Octal) == TD_CODEC_C_UTF8_OCTAL);
} // namespace td
