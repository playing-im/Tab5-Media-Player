/* SPDX-License-Identifier: MIT */
#pragma once

namespace eco_screen {

// Screen-off is a NIGHT feature: it is only allowed from 21:00 local time.
// Before that the idle timeout must not switch the panel off. When there is
// no valid clock yet (the station never supplied one), the previous behavior
// is kept so an un-networked panel still sleeps on idle instead of staying
// lit forever.
inline bool night_allowed(long epoch_s, int local_hour) {
    if (epoch_s < 1700000000L) return true;
    return local_hour >= 21;
}

// Configurable form used by the device/portal Eco settings. The original
// helper above keeps its legacy defaults (night-only on, unknown-clock off
// allowed) so existing callers/tests do not silently change behavior.
inline bool timeout_allowed(long epoch_s, int local_hour, bool night_only,
                            bool no_clock_allow_off) {
    if (!night_only) return true;
    if (epoch_s < 1700000000L) return no_clock_allow_off;
    return local_hour >= 21;
}

}  // namespace eco_screen
