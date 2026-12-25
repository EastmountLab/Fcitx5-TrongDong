/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "snapshot.hpp"
#include <span>

namespace td {
bool isReopenKey(const TdEngine&, uint32_t key);
bool reopenEchoKeys(const TdEngine&, TdContext&, const Snapshot& echo, const Snapshot& original,
                    bool canPlaceCursor, std::span<const uint32_t> keys, TdPlan&);
bool reopenWord(const TdEngine&, TdContext&, const Snapshot&, bool canPlaceCursor, uint32_t key,
                TdPlan&);
} // namespace td
