/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "runtime.hpp"
#include <optional>
#include <string_view>

namespace td {
constexpr size_t maxSurround = 16 * 1024;
enum class Lane : uint8_t {
    Preedit, Surrounding,
#if TD_WITH_EBPF
    Ebpf,
#endif
#if TD_WITH_UINPUT
    Uinput,
#endif
    Pass
};
inline constexpr bool isDirect(Lane lane) {
#if TD_WITH_EBPF
    if (lane == Lane::Ebpf) return true;
#endif
#if TD_WITH_UINPUT
    if (lane == Lane::Uinput) return true;
#endif
    return false;
}
inline constexpr bool isDirectMode(uint8_t mode) {
#if TD_WITH_EBPF
    if (mode == TD_MODE_EBPF) return true;
#endif
#if TD_WITH_UINPUT
    if (mode == TD_MODE_UINPUT) return true;
#endif
    return false;
}

struct Snapshot {
    std::string_view text;
    size_t byteCursor;
    uint32_t cursor;
    uint64_t revision;
};

bool focused(const TdFrame&);
bool hasPreedit(const TdFrame&);
std::optional<std::string_view> view(TdBytes, size_t max);
std::string_view application(const TdFrame&);
std::optional<Snapshot> snapshot(const TdFrame&);

} // namespace td
