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

    // Portal-configurable policy: night-only can be disabled, and an unknown
    // clock can either preserve the old timeout or stay safely awake.
    check(eco_screen::timeout_allowed(kValidEpoch, 12, false, false), "any-time eco ignores the hour");
    check(!eco_screen::timeout_allowed(kValidEpoch, 12, true, true), "valid daytime clock still suppresses");
    check(eco_screen::timeout_allowed(kValidEpoch, 21, true, false), "21:xx allows timeout without a clock fallback");
    check(!eco_screen::timeout_allowed(0, 12, true, false), "unknown clock can stay awake");
    check(eco_screen::timeout_allowed(0, 12, true, true), "unknown clock can preserve old timeout");
    check(eco_screen::timeout_allowed(0, 12, false, false), "any-time eco ignores an unknown clock");

    if (failures == 0) std::printf("eco night gate tests passed\n");
    return failures == 0 ? 0 : 1;
}
