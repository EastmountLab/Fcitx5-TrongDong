/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "state.hpp"

namespace td {
bool planOutputBackspace(const TdEngine&, TdContext&, Lane, const std::optional<Snapshot>&,
                         TdPlan&);
}
