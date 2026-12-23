// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "state.hpp"

namespace td {
bool appendWhileAwaitingEcho(const TdEngine&, TdContext&, uint32_t key, TdPlan&);

} // namespace td
