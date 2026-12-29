/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include <fcitx/addoninstance.h>
#include <string>

// Layout is the Fcitx RMLVO spelling (e.g. us, us-dvorak, trongdong_us).
// Empty clears Trống Đồng's override in the current group.
FCITX_ADDON_DECLARE_FUNCTION(Addon, setInputLayout, bool(const std::string&));
FCITX_ADDON_DECLARE_FUNCTION(Addon, inputLayout, std::string());
