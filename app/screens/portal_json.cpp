/* SPDX-License-Identifier: MIT */
#include "portal_json.hpp"

#include <cstdlib>

namespace portal_json {

std::string string(const std::string &object, const char *key) {
    const std::string needle = std::string("\"") + key + "\":";
    const std::size_t at = object.find(needle);
    if (at == std::string::npos) return {};
    std::size_t pos = at + needle.size();
    while (pos < object.size() && object[pos] == ' ') pos++;
    if (pos >= object.size() || object[pos] != '"') return {};
    pos++;
    std::string out;
    while (pos < object.size() && object[pos] != '"') {
        if (object[pos] == '\\' && pos + 1 < object.size()) {
            pos++;
            if (object[pos] == 'n' || object[pos] == 'r' || object[pos] == 't') {
                out.push_back(' ');
            } else if (object[pos] == 'u' && pos + 4 < object.size()) {
                out += "?";
                pos += 4;
            } else {
                out.push_back(object[pos]);
            }
        } else {
            out.push_back(object[pos]);
        }
        pos++;
    }
    return out;
}

int integer(const std::string &object, const char *key, int fallback) {
    const std::string needle = std::string("\"") + key + "\":";
    const std::size_t at = object.find(needle);
    if (at == std::string::npos) return fallback;
    return std::atoi(object.c_str() + at + needle.size());
}

bool boolean(const std::string &object, const char *key) {
    const std::string needle = std::string("\"") + key + "\":";
    const std::size_t at = object.find(needle);
    if (at == std::string::npos) return false;
    std::size_t pos = at + needle.size();
    while (pos < object.size() && object[pos] == ' ') pos++;
    return object.compare(pos, 4, "true") == 0;
}

std::vector<std::string> objects(const std::string &body, const char *section) {
    std::vector<std::string> result;
    const std::string needle = std::string("\"") + section + "\":";
    const std::size_t at = body.find(needle);
    if (at == std::string::npos) return result;
    std::size_t pos = body.find('[', at);
    if (pos == std::string::npos) return result;
    bool in_string = false;
    bool escaped = false;
    int depth = 0;
    std::size_t start = std::string::npos;
    for (; pos < body.size(); pos++) {
        const char c = body[pos];
        if (in_string) {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') in_string = false;
            continue;
        }
        if (c == '"') in_string = true;
        else if (c == '{') {
            if (depth++ == 0) start = pos;
        } else if (c == '}') {
            if (--depth == 0 && start != std::string::npos) {
                result.push_back(body.substr(start, pos - start + 1));
                start = std::string::npos;
            }
        } else if (c == ']' && depth == 0) break;
    }
    return result;
}

std::vector<std::string> string_array(const std::string &body, const char *section) {
    std::vector<std::string> out;
    const std::string needle = std::string("\"") + section + "\":";
    const std::size_t at = body.find(needle);
    if (at == std::string::npos) return out;
    std::size_t pos = body.find('[', at);
    if (pos == std::string::npos) return out;
    pos++;
    while (pos < body.size()) {
        while (pos < body.size() && body[pos] != '"' && body[pos] != ']') pos++;
        if (pos >= body.size() || body[pos] == ']') break;
        pos++;
        std::string value;
        while (pos < body.size() && body[pos] != '"') {
            if (body[pos] == '\\' && pos + 1 < body.size()) pos++;
            value.push_back(body[pos++]);
        }
        pos++;
        out.push_back(value);
    }
    return out;
}

}  // namespace portal_json
