/* SPDX-License-Identifier: MIT */
#include "portal_time.hpp"

#include <cstdio>
#include <cstdlib>

namespace portal_time {

int days_from_civil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153u * (m + (m > 2 ? -3 : 9)) + 2u) / 5u + d - 1u;
    const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return era * 146097 + static_cast<int>(doe) - 719468;
}

void civil_from_days(int z, int &y, unsigned &m, unsigned &d) {
    z += 719468;
    const int era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    y = static_cast<int>(yoe) + era * 400;
    const unsigned doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    const unsigned mp = (5u * doy + 2u) / 153u;
    d = doy - (153u * mp + 2u) / 5u + 1u;
    m = mp + (mp < 10 ? 3 : -9);
    y += m <= 2;
}

int iso_weekday(int year, int month, int day) {
    // Monday = 0 .. Sunday = 6; 1970-01-01 was a Thursday (3).
    const int z = days_from_civil(year, static_cast<unsigned>(month), static_cast<unsigned>(day));
    return ((z + 3) % 7 + 7) % 7;
}

bool is_leap_year(int y) {
    return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
}

int weeks_in_year(int y) {
    const int jan1 = iso_weekday(y, 1, 1);
    if (jan1 == 3) return 53;  // Thursday
    if (jan1 == 2 && is_leap_year(y)) return 53;  // Wednesday in a leap year
    return 52;
}

void step_week(int &year, int &week, int delta) {
    if (delta > 0) {
        for (int i = 0; i < delta; i++) {
            if (week >= weeks_in_year(year)) {
                year++;
                week = 1;
            } else {
                week++;
            }
        }
    } else {
        for (int i = 0; i < -delta; i++) {
            if (week <= 1) {
                year--;
                week = weeks_in_year(year);
            } else {
                week--;
            }
        }
    }
}

std::string week_key(int year, int week) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%04d-W%02d", year, week);
    return buffer;
}

int week_number_of(const std::string &key) {
    const std::size_t w = key.find('W');
    if (w == std::string::npos) return std::atoi(key.c_str());
    return std::atoi(key.c_str() + w + 1);
}

bool parse_week_key(const std::string &key, int &year, int &week) {
    if (key.size() < 7) return false;
    year = std::atoi(key.c_str());
    week = week_number_of(key);
    return year > 2000 && week >= 1 && week <= 53;
}

std::string monday_of(int year, int week) {
    // The ISO week's Thursday sits at (year-01-04's week Thursday) + 7*(week-1).
    const int jan4 = days_from_civil(year, 1, 4);
    const int jan4_weekday = iso_weekday(year, 1, 4);
    const int first_monday = jan4 - jan4_weekday;
    const int monday = first_monday + (week - 1) * 7;
    int y = 0;
    unsigned m = 0, d = 0;
    civil_from_days(monday, y, m, d);
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "%04d-%02u-%02u", y, m, d);
    return buffer;
}

std::string date_of_day(int year, int week, int day_index) {
    const std::string monday = monday_of(year, week);
    const int y = std::atoi(monday.c_str());
    const unsigned m = static_cast<unsigned>(std::atoi(monday.c_str() + 5));
    const unsigned d = static_cast<unsigned>(std::atoi(monday.c_str() + 8));
    const int z = days_from_civil(y, m, d) + day_index;
    int cy = 0;
    unsigned cm = 0, cd = 0;
    civil_from_days(z, cy, cm, cd);
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "%04d-%02u-%02u", cy, cm, cd);
    return buffer;
}

}  // namespace portal_time
