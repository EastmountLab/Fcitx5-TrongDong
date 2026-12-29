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

#if defined(TD_DAEMON_LOG) && TD_DAEMON_LOG
namespace td {
void setDaemonLogLevel(unsigned level);
bool daemonLogEnabled(fcitx::LogLevel level);
}
#define TD_LOG(level, msg) \
    for (bool tdLogEnabled = td::daemonLogEnabled(fcitx::LogLevel::level); tdLogEnabled; tdLogEnabled = false) \
        FCITX_LOGC(td::tdLog, level) << "[trongdong] " << msg
#else
#define TD_LOG(level, msg) FCITX_LOGC(td::tdLog, level) << "[trongdong] " << msg
#endif

#define TD_DEBUG(msg) TD_LOG(Debug, msg)
#define TD_INFO(msg)  TD_LOG(Info, msg)
#define TD_WARN(msg)  TD_LOG(Warn, msg)
#define TD_ERROR(msg) TD_LOG(Error, msg)
