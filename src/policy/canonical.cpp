/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "canonical.hpp"
#include "text.hpp"
#include <cstdlib>
#include <memory>
#include <utf8proc.h>

namespace td {
namespace {
constexpr auto nfd = static_cast<utf8proc_option_t>(UTF8PROC_STABLE | UTF8PROC_DECOMPOSE);
using Buffer = std::unique_ptr<uint8_t, decltype(&std::free)>;

const uint8_t* bytes(std::string_view text) {
    return reinterpret_cast<const uint8_t*>(text.empty() ? "" : text.data());
}

std::pair<Buffer, utf8proc_ssize_t> decompose(std::string_view text) {
    uint8_t* result = nullptr;
    const auto size = utf8proc_map(bytes(text), text.size(), &result, nfd);
    return {Buffer(result, &std::free), size};
}
} // namespace

bool canonicalEqual(std::string_view left, std::string_view right) {
    if (left == right)
        return true;
    if (left.empty() || right.empty() || (!anyScalar(left, [](uint32_t ch) {
            return ch >= 128;
        }) && !anyScalar(right, [](uint32_t ch) { return ch >= 128; })))
        return false;
    const auto [a, aSize] = decompose(left);
    const auto [b, bSize] = decompose(right);
    return aSize >= 0 && aSize == bSize &&
           std::string_view(reinterpret_cast<const char*>(a.get()), aSize) ==
               std::string_view(reinterpret_cast<const char*>(b.get()), bSize);
}

std::optional<size_t> canonicalSuffix(std::string_view text, std::string_view suffix) {
    if (text.ends_with(suffix))
        return text.size() - suffix.size();
    auto needed = utf8proc_decompose(bytes(suffix), suffix.size(), nullptr, 0, nfd);
    auto start = text.size();
    // NFD preserves the number of decomposed scalars across composition.
    // Stop at a real app scalar boundary; never split a precomposed character.
    while (needed > 0 && start) {
        auto at = start - 1;
        while (at && continuation(text[at]))
            --at;
        utf8proc_int32_t ch;
        if (utf8proc_iterate(bytes(text.substr(at, start - at)), start - at, &ch) <= 0)
            return std::nullopt;
        const auto count = utf8proc_decompose_char(ch, nullptr, 0, nfd, nullptr);
        if (count <= 0)
            return std::nullopt;
        needed -= count;
        start = at;
    }
    if (needed != 0 || !canonicalEqual(text.substr(start), suffix))
        return std::nullopt;
    return start;
}
} // namespace td
