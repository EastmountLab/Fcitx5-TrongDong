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
#if TD_WITH_EBPF
enum class Lane : uint8_t { Preedit, Surrounding, Ebpf, Pass };
#else
enum class Lane : uint8_t { Preedit, Surrounding, Pass };
#endif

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
