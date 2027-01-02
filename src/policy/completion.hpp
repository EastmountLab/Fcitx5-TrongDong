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
// Raw direct-lane keys have no protocol-level selection primitive: a Backspace
// deletes an active selection before touching owned text. Translate a
// verified selection around the cursor into the Backspace count the raw
// lane must emit, leaving plan.erase unchanged when the frame is not a
// verified selection over the owned prefix.
uint32_t rawKeyEraseForSelection(const TdFrame&, string_view ownedBefore, const TdPlan&);
} // namespace td
