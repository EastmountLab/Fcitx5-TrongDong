/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "log.hpp"

#if defined(TD_DAEMON_LOG) && TD_DAEMON_LOG
#include <atomic>
#endif

namespace td {
#if defined(TD_DAEMON_LOG) && TD_DAEMON_LOG
namespace {
std::atomic<unsigned> daemonLogLevel{static_cast<unsigned>(fcitx::LogLevel::Info)};
}
// The category stays fixed after startup. Worker threads only read
// the atomic threshold supplied by the addon via IPC.
FCITX_DEFINE_LOG_CATEGORY(tdLog, "trongdong", fcitx::LogLevel::Debug);
void setDaemonLogLevel(unsigned level) {
    daemonLogLevel.store(level, std::memory_order_relaxed);
}
bool daemonLogEnabled(fcitx::LogLevel level) {
    return daemonLogLevel.load(std::memory_order_relaxed) >= static_cast<unsigned>(level);
}
#else
FCITX_DEFINE_LOG_CATEGORY(tdLog, "trongdong", fcitx::LogLevel::Info);
#endif
}
