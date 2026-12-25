/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "state.hpp"

namespace td {
std::optional<std::string> completionSnapshot(const TdContext&, const TdFrame&);
bool earlierCompletion(const TdContext&, const TdFrame&);
bool continueCompletion(const TdEngine&, TdContext&, const TdFrame&, uint32_t key, TdPlan&);
} // namespace td
