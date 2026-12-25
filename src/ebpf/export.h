/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#if defined(__GNUC__) || defined(__clang__)
#define TD_EXPORT __attribute__((visibility("default")))
#else
#define TD_EXPORT
#endif
