/* SPDX-License-Identifier: MIT */
// Unit check for the night-only eco gate (app/eco_night.hpp).
#include "../../app/eco_night.hpp"

#include <cstdio>

namespace {
int failures = 0;

void check(bool condition, const char *label) {
    if (!condition) {
        std::printf("FAIL: %s\n", label);
        ++failures;
    }
}
}  // namespace

int main() {
    constexpr long kValidEpoch = 1700000000L;

    check(!eco_screen::night_allowed(kValidEpoch, 0), "midnight is not night");
    check(!eco_screen::night_allowed(kValidEpoch, 12), "noon is not night");
    check(!eco_screen::night_allowed(kValidEpoch, 20), "20:xx is not night");
    check(eco_screen::night_allowed(kValidEpoch, 21), "21:xx is night");
    check(eco_screen::night_allowed(kValidEpoch, 23), "23:xx is night");

    // No valid clock yet: keep the previous behavior (panel may still sleep).
    check(eco_screen::night_allowed(0, 12), "unknown clock keeps old behavior");
    check(eco_screen::night_allowed(1700000000L - 1, 12), "pre-epoch keeps old behavior");

    if (failures == 0) std::printf("eco night gate tests passed\n");
    return failures == 0 ? 0 : 1;
}
