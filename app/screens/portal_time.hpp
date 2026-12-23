/* SPDX-License-Identifier: MIT */
#pragma once

#include <string>

// ISO week arithmetic shared by the Portal tabs (same rules the planner
// screen uses: Monday-first ISO weeks, week keys "2026-W52").
namespace portal_time {

int days_from_civil(int y, unsigned m, unsigned d);
void civil_from_days(int z, int &y, unsigned &m, unsigned &d);
int iso_weekday(int year, int month, int day);  // Monday = 0 .. Sunday = 6
bool is_leap_year(int y);
int weeks_in_year(int y);
void step_week(int &year, int &week, int delta);
std::string week_key(int year, int week);
int week_number_of(const std::string &key);
bool parse_week_key(const std::string &key, int &year, int &week);

/** The ISO date (YYYY-MM-DD) of `day_index` (0=MON..6=SUN) in an ISO week. */
std::string date_of_day(int year, int week, int day_index);
/** The Monday (YYYY-MM-DD) of an ISO week. */
std::string monday_of(int year, int week);

}  // namespace portal_time
