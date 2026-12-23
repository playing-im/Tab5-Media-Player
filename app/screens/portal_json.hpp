/* SPDX-License-Identifier: MIT */
#pragma once

#include <string>
#include <vector>

// Flat-JSON helpers shared by the Portal tab feeds. Same hand-rolled parsers
// the planner screen already used (no device JSON dependency), moved out of
// planner_screen.cpp so four more feeds do not copy them again.
namespace portal_json {

std::string string(const std::string &object, const char *key);
int integer(const std::string &object, const char *key, int fallback = 0);
bool boolean(const std::string &object, const char *key);
std::vector<std::string> objects(const std::string &body, const char *section);
std::vector<std::string> string_array(const std::string &body, const char *section);

}  // namespace portal_json
