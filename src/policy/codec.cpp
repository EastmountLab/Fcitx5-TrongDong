/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "codec.hpp"
#include "auto-keymap/codec-inventory.h"
#include "text.hpp"

#include <algorithm>
#include <array>
#include <cstring>

namespace td {
namespace {
constexpr std::array<const BronzeCoreEncoder*, codecNames.size()> encoders{
    &BRONZECORE_ENCODER_UTF8,          &BRONZECORE_ENCODER_TCVN3,
    &BRONZECORE_ENCODER_VNI_WINDOWS,   &BRONZECORE_ENCODER_UTF8,
    &BRONZECORE_ENCODER_VIQR,          &BRONZECORE_ENCODER_VISCII,
    &BRONZECORE_ENCODER_WINDOWS_1258,  &BRONZECORE_ENCODER_VPS,
    &BRONZECORE_ENCODER_BKHCM1,        &BRONZECORE_ENCODER_BKHCM2,
    &BRONZECORE_ENCODER_VIETWARE_FULL, &BRONZECORE_ENCODER_VIETWARE_X,
    &BRONZECORE_ENCODER_NCR_DECIMAL,   &BRONZECORE_ENCODER_NCR_HEX,
    &BRONZECORE_ENCODER_C_UNICODE,     &BRONZECORE_ENCODER_C_UTF8_OCTAL,
};

constexpr bool unicode(Codec codec) {
    return codec == Codec::Unicode || codec == Codec::UnicodeNfd;
}
constexpr bool fontEncoding(Codec codec) {
    return !unicode(codec) && codec != Codec::Viqr && codec < Codec::NcrDecimal;
}
constexpr std::array<uint32_t, 32> western{
    0x20ac, 0,      0x201a, 0x192,  0x201e, 0x2026, 0x2020, 0x2021, 0x2c6,  0x2030, 0x160,
    0x2039, 0x152,  0,      0x17d,  0,      0,      0x2018, 0x2019, 0x201c, 0x201d, 0x2022,
    0x2013, 0x2014, 0x2dc,  0x2122, 0x161,  0x203a, 0x153,  0,      0x17e,  0x178,
};

bool appendGlyph(uint32_t scalar, std::string& out, size_t limit) {
    if (scalar < 0x20 && !(scalar >= 9 && scalar <= 13))
        return false;
    if (scalar == 0x7f)
        return false;
    const size_t n = scalar < 0x80 ? 1 : scalar < 0x800 ? 2 : 3;
    if (n > limit - out.size())
        return false;
    if (n == 1)
        out.push_back(static_cast<char>(scalar));
    else if (n == 2) {
        out.push_back(static_cast<char>(0xc0 | (scalar >> 6)));
        out.push_back(static_cast<char>(0x80 | (scalar & 0x3f)));
    } else {
        out.push_back(static_cast<char>(0xe0 | (scalar >> 12)));
        out.push_back(static_cast<char>(0x80 | ((scalar >> 6) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | (scalar & 0x3f)));
    }
    return true;
}
bool appendEncoded(Codec codec, std::string_view bytes, std::string& out, size_t limit) {
    if (!fontEncoding(codec)) {
        if (bytes.size() > limit - out.size())
            return false;
        out.append(bytes);
        return true;
    }
    for (const unsigned char byte : bytes) {
        const auto cp = codecByteCodepoint(byte);
        if (!appendGlyph(cp, out, limit))
            return false;
    }
    return true;
}
bool dLike(std::string_view text) {
    return text.starts_with('d') || text.starts_with('D') || text.starts_with("đ") ||
           text.starts_with("Đ");
}
bool includesCombining(std::string_view text) {
    return text.size() >= 2 && static_cast<uint8_t>(text[0]) == 0xcc &&
           static_cast<uint8_t>(text[1]) >= 0x80 && static_cast<uint8_t>(text[1]) <= 0xa3;
}
} // namespace

uint32_t codecByteCodepoint(unsigned char byte) {
    return byte >= 0x80 && byte <= 0x9f ? western[byte - 0x80] : byte;
}

const BronzeCoreEncoder* codecEncoder(Codec codec) {
    const auto index = static_cast<size_t>(codec);
    return index < encoders.size() ? encoders[index] : nullptr;
}

std::span<const uint32_t> codecInventory(Codec codec) {
    const auto* inventory = td_codec_inventory(static_cast<uint8_t>(codec));
    if (!inventory)
        return {};
    return {inventory->codepoints, inventory->count};
}

int codecInventoryIndex(Codec codec, uint32_t codepoint) {
    return td_codec_inventory_index(static_cast<uint8_t>(codec), codepoint);
}

std::string_view renderCodec(Codec codec, bool unicodeNfd, const BronzeCore& core,
                             BronzeCoreConfig cfg, WordBuffer& utf8, std::string& output,
                             size_t limit) {
    if (!unicode(codec)) {
        std::array<char, 64 * BRONZECORE_ENCODE_GLYPH_CAPACITY> bytes{};
        const auto r = bronzecore_render(&core, cfg, encoders[static_cast<size_t>(codec)],
                                         bytes.data(), bytes.size());
        output.clear();
        if (r.status == BRONZECORE_OUTPUT_OK &&
            appendEncoded(codec, {bytes.data(), r.bytes}, output, limit))
            return output;
    }
    auto encoder = BRONZECORE_ENCODER_UTF8;
    if (outputNfd(codec, unicodeNfd))
        encoder.options |= BRONZECORE_ENCODER_NFD;
    const auto r = bronzecore_render(&core, cfg, &encoder, utf8.data(), utf8.size());
    return {utf8.data(), r.status == BRONZECORE_OUTPUT_OK ? r.bytes : 0};
}

bool encodeCommit(Codec codec, const BronzeCore& state, BronzeCoreConfig config,
                  std::string& output, size_t limit) {
    if (unicode(codec))
        return false;
    std::array<char, 64 * BRONZECORE_ENCODE_GLYPH_CAPACITY> bytes;
    const auto result = bronzecore_commit(&state, config, encoders[static_cast<size_t>(codec)],
                                          bytes.data(), bytes.size());
    output.clear();
    if (result.status == BRONZECORE_OUTPUT_OK &&
        appendEncoded(codec, {bytes.data(), result.bytes}, output, limit))
        return true;
    output.clear();
    return false;
}

std::string_view projectCodec(Codec codec, std::string_view text, std::string& output,
                              size_t limit) {
    if (unicode(codec) || (fontEncoding(codec) &&
                           std::ranges::all_of(text, [](unsigned char b) { return b < 0x80; })))
        return text;
    output.clear();
    const bool viqr = codec == Codec::Viqr;
    bool previousD = false;
    auto rest = text;
    while (!rest.empty()) {
        auto width = *byteAt(rest, 1);
        while (includesCombining(rest.substr(width)))
            width += 2;
        const auto glyph = rest.substr(0, width);
        rest.remove_prefix(width);
        const bool currentD = viqr && dLike(glyph);
        const auto scalar = scalarAt(glyph, 0);
        if (!scalar)
            return text;
        const auto cp = scalar->first;
        BronzeCore state{};
        if (glyph.size() == 1 && (cp < 'A' || (cp > 'Z' && cp < 'a') || cp > 'z')) {
            if ((cp >= 9 && cp <= 13) && fontEncoding(codec)) {
                if (!appendGlyph(cp, output, limit))
                    return text;
                previousD = false;
                continue;
            }
            if (!bronzecore_key(&state, &BRONZECORE_TELEX, 0, BRONZECORE_ESCAPE(cp)))
                return text;
        } else {
            std::array<char, 16> one{};
            if (glyph.size() >= one.size())
                return text;
            std::memcpy(one.data(), glyph.data(), glyph.size());
            if (!bronzecore_import(&state, 0, one.data())) {
                if (!fontEncoding(codec) || width != *byteAt(glyph, 1) ||
                    std::ranges::find(western, cp) == western.end() ||
                    !appendGlyph(cp, output, limit))
                    return text;
                previousD = false;
                continue;
            }
        }
        if (currentD && glyph.size() == 1 && (previousD || dLike(rest)) &&
            !appendGlyph('\\', output, limit))
            return text;
        std::array<char, BRONZECORE_ENCODE_GLYPH_CAPACITY> bytes{};
        const auto r = bronzecore_render(&state, 0, encoders[static_cast<size_t>(codec)],
                                         bytes.data(), bytes.size());
        if (r.status != BRONZECORE_OUTPUT_OK ||
            !appendEncoded(codec, {bytes.data(), r.bytes}, output, limit))
            return text;
        previousD = currentD;
    }
    return output;
}
} // namespace td
