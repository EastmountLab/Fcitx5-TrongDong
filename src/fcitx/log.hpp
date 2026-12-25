/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include <fcitx-utils/log.h>

namespace td {
FCITX_DECLARE_LOG_CATEGORY(tdLog);
}

#define TD_DEBUG(msg) FCITX_LOGC(td::tdLog, Debug) << "[trongdong] " << msg
#define TD_INFO(msg)  FCITX_LOGC(td::tdLog, Info) << "[trongdong] " << msg
#define TD_WARN(msg)  FCITX_LOGC(td::tdLog, Warn) << "[trongdong] " << msg
#define TD_ERROR(msg) FCITX_LOGC(td::tdLog, Error) << "[trongdong] " << msg
