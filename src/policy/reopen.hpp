// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "snapshot.hpp"

namespace td {
bool reopenWord(const TdEngine&, TdContext&, const Snapshot&, bool canPlaceCursor, uint32_t key,
                TdPlan&);
} // namespace td
