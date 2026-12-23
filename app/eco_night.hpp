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

}  // namespace eco_screen
