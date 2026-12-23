/* SPDX-License-Identifier: MIT */
#include "station_client.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>

#ifdef ESP_PLATFORM
#include "wifi_manager.hpp"
#endif

namespace station {

namespace {

#ifdef ESP_PLATFORM
// Calling lwIP's socket() before the Wi-Fi manager's bring_up() creates the
// tcpip thread asserts with "tcpip_send_msg_wait_sem ... Invalid mbox".
// The manager reports Off until bring_up runs; callers wait rather than crash.
bool network_stack_ready() {
    return wifi::manager().status().state != wifi::State::Off;
}
#endif
// The host and port the device's station answers on. The simulator build lets
// a developer point at a station on another machine or port with
// TAB5_STATION_HOST / TAB5_STATION_PORT (e.g. a local station on 127.0.0.1);
// the device build always uses the fixed LAN pair.
const char *station_host() {
#ifdef ESP_PLATFORM
    return kHost;
#else
    static const std::string value = [] {
        const char *env = std::getenv("TAB5_STATION_HOST");
        return std::string(env && *env ? env : kHost);
    }();
    return value.c_str();
#endif
}

uint16_t station_port() {
#ifdef ESP_PLATFORM
    return kPort;
#else
    static const uint16_t value = [] {
        const char *env = std::getenv("TAB5_STATION_PORT");
        const int parsed = env && *env ? std::atoi(env) : 0;
        return parsed > 0 && parsed <= 65535 ? static_cast<uint16_t>(parsed) : kPort;
    }();
    return value;
#endif
}
}  // namespace

const char *host() { return station_host(); }
uint16_t port() { return station_port(); }

const char *call_status_name(CallStatus status) {
    switch (status) {
        case CallStatus::Ok: return "ok";
        case CallStatus::Refused: return "refused";
        case CallStatus::Timeout: return "timeout";
        case CallStatus::Unreachable: return "unreachable";
        case CallStatus::HttpError: return "http-error";
    }
    return "unknown";
}

bool connect_with_timeout(int fd, const char *host, uint16_t port, int timeout_s,
                           CallStatus *status) {
    if (status) *status = CallStatus::Unreachable;
    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    if (inet_pton(AF_INET, host, &address.sin_addr) != 1) return false;

    const int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) return false;
    const int rc = connect(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address));
    if (rc != 0) {
        if (errno != EINPROGRESS) {
            if (status) {
                *status = (errno == ECONNREFUSED)   ? CallStatus::Refused
                         : (errno == ETIMEDOUT)      ? CallStatus::Timeout
                         : (errno == ENETUNREACH || errno == EHOSTUNREACH)
                                                    ? CallStatus::Unreachable
                                                    : CallStatus::Timeout;
            }
            fcntl(fd, F_SETFL, flags);
            return false;
        }
        fd_set writable;
        FD_ZERO(&writable);
        FD_SET(fd, &writable);
        timeval deadline = { timeout_s > 0 ? timeout_s : 1, 0 };
        const int ready = select(fd + 1, nullptr, &writable, nullptr, &deadline);
        if (ready <= 0) {
            if (status) *status = CallStatus::Timeout;
            fcntl(fd, F_SETFL, flags);
            return false;
        }
        int error = 0;
        socklen_t length = sizeof(error);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) < 0 || error != 0) {
            if (status) {
                *status = (error == ECONNREFUSED) ? CallStatus::Refused
                         : (error == ETIMEDOUT)    ? CallStatus::Timeout
                                                   : CallStatus::Unreachable;
            }
            fcntl(fd, F_SETFL, flags);
            return false;
        }
    }
    fcntl(fd, F_SETFL, flags);
    if (status) *status = CallStatus::Ok;
    return true;
}

bool http_call(const char *method, const char *path, const char *body,
               std::string *response, CallStatus *status) {
    if (status) *status = CallStatus::Unreachable;
#ifdef ESP_PLATFORM
    if (!network_stack_ready()) return false;
#endif
    const int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) return false;
    // A favorite toggle may wait up to 20 s in the bridge (station waits 25 s);
    // keep the device call long enough to receive that answer, while state and
    // other calls keep the short 8 s budget.
    const bool is_control = path && std::strcmp(path, "/music/control") == 0;
    const int timeout_s = is_control ? 30 : 8;
    timeval timeout = { timeout_s, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    if (!connect_with_timeout(fd, station_host(), station_port(), timeout_s, status)) {
        close(fd);
        return false;
    }
    const std::string payload = body ? body : "";
    std::string request = std::string(method) + " " + path + " HTTP/1.0\r\nHost: " +
                          station_host() + "\r\nConnection: close\r\n";
    if (body) {
        request += "Content-Type: application/json\r\nContent-Length: " +
                   std::to_string(payload.size()) + "\r\n";
    }
    request += "\r\n" + payload;
    std::size_t sent = 0;
    while (sent < request.size()) {
        const ssize_t n = send(fd, request.data() + sent, request.size() - sent, 0);
        if (n <= 0) {
            close(fd);
            return false;
        }
        sent += static_cast<std::size_t>(n);
    }
    std::string raw;
    char buffer[4096];
    while (raw.size() < 4 * 1024 * 1024) {
        const ssize_t n = recv(fd, buffer, sizeof(buffer), 0);
        if (n <= 0) break;
        raw.append(buffer, static_cast<std::size_t>(n));
    }
    close(fd);
    const std::size_t split = raw.find("\r\n\r\n");
    if (split == std::string::npos) {
        if (status) *status = CallStatus::HttpError;
        return false;
    }
    const std::string headers = raw.substr(0, split);
    *response = raw.substr(split + 4);
    const bool ok = headers.find(" 200 ") != std::string::npos ||
                    headers.find(" 202 ") != std::string::npos;
    if (!ok && status) *status = CallStatus::HttpError;
    return ok;
}

bool http_get_binary(const char *path, uint8_t *dest, size_t capacity,
                     size_t *written, int timeout_seconds) {
    if (!dest || capacity == 0 || !written) return false;
    *written = 0;
#ifdef ESP_PLATFORM
    if (!network_stack_ready()) return false;
#endif
    const int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) return false;
    const int connect_timeout = timeout_seconds > 0 ? timeout_seconds : 10;
    timeval timeout = { connect_timeout, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    if (!connect_with_timeout(fd, station_host(), station_port(), connect_timeout)) {
        close(fd);
        return false;
    }
    const std::string request = std::string("GET ") + path +
                                " HTTP/1.0\r\nHost: " + station_host() +
                                "\r\nConnection: close\r\n\r\n";
    std::size_t sent = 0;
    while (sent < request.size()) {
        const ssize_t n = send(fd, request.data() + sent, request.size() - sent, 0);
        if (n <= 0) {
            close(fd);
            return false;
        }
        sent += static_cast<std::size_t>(n);
    }
    std::string headers;
    char buffer[1024];
    std::size_t header_end = std::string::npos;
    while (header_end == std::string::npos && headers.size() < 16384) {
        const ssize_t n = recv(fd, buffer, sizeof(buffer), 0);
        if (n <= 0) {
            close(fd);
            return false;
        }
        headers.append(buffer, static_cast<std::size_t>(n));
        header_end = headers.find("\r\n\r\n");
    }
    if (header_end == std::string::npos) {
        close(fd);
        return false;
    }
    const std::size_t body_start = header_end + 4;
    const bool ok = headers.find(" 200 ") != std::string::npos;
    std::size_t filled = std::min(capacity, headers.size() - body_start);
    if (filled > 0) std::memcpy(dest, headers.data() + body_start, filled);
    headers.clear();
    while (ok && filled < capacity) {
        const ssize_t n = recv(fd, dest + filled, capacity - filled, 0);
        if (n <= 0) break;
        filled += static_cast<std::size_t>(n);
    }
    close(fd);
    *written = filled;
    return ok && filled == capacity;
}

bool http_stream_binary(const char *path,
                        const std::function<bool(uint8_t *, size_t)> &on_chunk,
                        int timeout_seconds) {
    if (!on_chunk) return false;
#ifdef ESP_PLATFORM
    if (!network_stack_ready()) return false;
#endif
    const int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) return false;
    const int timeout = timeout_seconds > 0 ? timeout_seconds : 10;
    timeval tv = { timeout, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    if (!connect_with_timeout(fd, station_host(), station_port(), timeout)) {
        close(fd);
        return false;
    }
    const std::string request = std::string("GET ") + path +
                                " HTTP/1.0\r\nHost: " + station_host() +
                                "\r\nConnection: close\r\n\r\n";
    std::size_t sent = 0;
    while (sent < request.size()) {
        const ssize_t n = send(fd, request.data() + sent, request.size() - sent, 0);
        if (n <= 0) {
            close(fd);
            return false;
        }
        sent += static_cast<std::size_t>(n);
    }
    std::string headers;
    char buffer[2048];
    std::size_t header_end = std::string::npos;
    while (header_end == std::string::npos && headers.size() < 16384) {
        const ssize_t n = recv(fd, buffer, sizeof(buffer), 0);
        if (n <= 0) {
            close(fd);
            return false;
        }
        headers.append(buffer, static_cast<std::size_t>(n));
        header_end = headers.find("\r\n\r\n");
    }
    if (header_end == std::string::npos) {
        close(fd);
        return false;
    }
    const bool ok = headers.find(" 200 ") != std::string::npos;
    const std::size_t body_start = header_end + 4;
    bool keep_going = ok;
    if (keep_going && headers.size() > body_start) {
        uint8_t tail[2048];
        const std::size_t tail_len = std::min(sizeof(tail), headers.size() - body_start);
        std::memcpy(tail, headers.data() + body_start, tail_len);
        keep_going = on_chunk(tail, tail_len);
    }
    headers.clear();
    while (keep_going) {
        const ssize_t n = recv(fd, buffer, sizeof(buffer), 0);
        if (n <= 0) break;
        if (!on_chunk(reinterpret_cast<uint8_t *>(buffer), static_cast<std::size_t>(n))) {
            keep_going = false;
            break;
        }
    }
    close(fd);
    return ok && keep_going;
}

}  // namespace station
