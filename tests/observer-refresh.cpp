// SPDX-License-Identifier: GPL-3.0-or-later

#include "observer-refresh.hpp"

int main() {
    using namespace observer_refresh;
    static_assert(scanCause(false, false, false, false) == Cause::None);
    static_assert(scanCause(true, false, false, false) == Cause::Event);
    static_assert(scanCause(true, true, true, true) == Cause::Event);
    static_assert(scanCause(false, true, true, false) == Cause::Retry);
    static_assert(scanCause(false, false, true, false) == Cause::Watchdog);
    static_assert(scanCause(false, false, false, true) == Cause::Watchdog);
    static_assert(!needsFastRetry(false, true, false));
    static_assert(needsFastRetry(true, true, false));
    static_assert(needsFastRetry(false, false, false));
    static_assert(needsFastRetry(false, true, true));
    static_assert(needsFastRetry(true, false, true));
}
