/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>

namespace td {
using std::string_view;

inline bool continuation(unsigned char byte) { return (byte & 0xc0) == 0x80; }
inline std::optional<std::pair<uint32_t, size_t>> scalarAt(string_view text, size_t offset) {
    if (offset >= text.size())
        return std::nullopt;
    const auto first = static_cast<unsigned char>(text[offset]);
    if (first < 0x80)
        return std::pair{static_cast<uint32_t>(first), size_t{1}};
    size_t width = first < 0xe0 ? 2 : first < 0xf0 ? 3 : 4;
    if (offset + width > text.size() || (width == 2 && first < 0xc2) ||
        (width == 3 && first == 0xe0 && static_cast<unsigned char>(text[offset + 1]) < 0xa0) ||
        (width == 3 && first == 0xed && static_cast<unsigned char>(text[offset + 1]) >= 0xa0) ||
        (width == 4 && first == 0xf0 && static_cast<unsigned char>(text[offset + 1]) < 0x90) ||
        (width == 4 && first == 0xf4 && static_cast<unsigned char>(text[offset + 1]) >= 0x90) ||
        (width == 4 && first > 0xf4))
        return std::nullopt;
    uint32_t scalar = first & (width == 2 ? 0x1f : width == 3 ? 0x0f : 0x07);
    for (size_t i = 1; i < width; ++i) {
        const auto byte = static_cast<unsigned char>(text[offset + i]);
        if (!continuation(byte))
            return std::nullopt;
        scalar = (scalar << 6) | (byte & 0x3f);
    }
    return std::pair{scalar, width};
}
inline bool utf8Valid(string_view text) {
    for (size_t i = 0; i < text.size();) {
        const auto scalar = scalarAt(text, i);
        if (!scalar)
            return false;
        i += scalar->second;
    }
    return true;
}
inline size_t scalarCount(string_view text) {
    size_t count = 0;
    for (size_t i = 0; i < text.size();) {
        const auto scalar = scalarAt(text, i);
        if (!scalar)
            return count;
        i += scalar->second;
        ++count;
    }
    return count;
}
inline std::optional<size_t> byteAt(string_view text, size_t index) {
    size_t i = 0;
    for (; i < text.size() && index; --index) {
        ++i;
        while (i < text.size() && continuation(text[i])) {
            ++i;
        }
    }
    return index == 0 ? std::optional{i} : std::nullopt;
}
inline bool control(uint32_t ch) { return ch < 32 || (ch >= 0x7f && ch <= 0x9f); }
inline bool whitespace(uint32_t ch) {
    return (ch >= 9 && ch <= 13) || ch == 32 || ch == 0x85 || ch == 0xa0 || ch == 0x1680 ||
           (ch >= 0x2000 && ch <= 0x200a) || ch == 0x2028 || ch == 0x2029 || ch == 0x202f ||
           ch == 0x205f || ch == 0x3000;
}
template <class Predicate> bool anyScalar(string_view text, Predicate predicate) {
    for (size_t i = 0; i < text.size();) {
        const auto scalar = scalarAt(text, i);
        if (!scalar)
            return false;
        if (predicate(scalar->first)) {
            return true;
        }
        i += scalar->second;
    }
    return false;
}
inline string_view trim(string_view text) {
    constexpr string_view spaces = " \t\r\n\v\f";
    const auto first = text.find_first_not_of(spaces);
    return first == text.npos ? string_view{}
                              : text.substr(first, text.find_last_not_of(spaces) - first + 1);
}
inline string_view cut(string_view& text, char separator) {
    const auto end = text.find(separator);
    const auto result = text.substr(0, end);
    text = end == text.npos ? string_view{} : text.substr(end + 1);
    return result;
}
} // namespace td
