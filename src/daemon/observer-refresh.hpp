// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

namespace observer_refresh {
    enum class Cause { None, Event, Retry, Watchdog };

    constexpr Cause scanCause(bool requested, bool retryDue, bool watchdogDue, bool reapedClients) {
        if (requested)
            return Cause::Event;
        if (retryDue)
            return Cause::Retry;
        if (watchdogDue || reapedClients)
            return Cause::Watchdog;
        return Cause::None;
    }

    constexpr bool needsFastRetry(bool pending, bool dumpComplete, bool socketPresent) {
        return pending || !dumpComplete || socketPresent;
    }
}
