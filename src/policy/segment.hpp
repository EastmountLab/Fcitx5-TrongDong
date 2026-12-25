/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "state.hpp"

namespace td {
BronzeCoreSegmentOptions segmentOptions(const TdEngine&, Codec);
void segmentStep(const TdEngine&, TdContext&, Lane, const std::optional<Snapshot>&, uint32_t key,
                 TdPlan&);

} // namespace td
