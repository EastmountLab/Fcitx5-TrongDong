/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include <cstdint>
#include <fcitx-utils/utf8.h>
#include <optional>
#include <string_view>

namespace td {
using std::string_view;

inline bool utf8Valid(string_view text) { return text.empty() || fcitx::utf8::validate(text); }
inline bool continuation(unsigned char byte) { return (byte & 0xc0) == 0x80; }
inline size_t scalarCount(string_view text) { return fcitx::utf8::length(text); }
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
    for (const uint32_t ch : fcitx::utf8::MakeUTF8CharRange(text)) {
        if (predicate(ch)) {
            return true;
        }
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
