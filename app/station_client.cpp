/* SPDX-License-Identifier: MIT */
#include "station_client.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>

namespace station {

bool http_call(const char *method, const char *path, const char *body,
               std::string *response) {
    const int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) return false;
    timeval timeout = { 8, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_port = htons(kPort);
    inet_pton(AF_INET, kHost, &address.sin_addr);
    if (connect(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) != 0) {
        close(fd);
        return false;
    }
    const std::string payload = body ? body : "";
    std::string request = std::string(method) + " " + path + " HTTP/1.0\r\nHost: " +
                          kHost + "\r\nConnection: close\r\n";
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
    if (split == std::string::npos) return false;
    const std::string headers = raw.substr(0, split);
    *response = raw.substr(split + 4);
    return headers.find(" 200 ") != std::string::npos ||
           headers.find(" 202 ") != std::string::npos;
}

bool http_get_binary(const char *path, uint8_t *dest, size_t capacity,
                     size_t *written) {
    if (!dest || capacity == 0 || !written) return false;
    *written = 0;
    const int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) return false;
    timeval timeout = { 10, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_port = htons(kPort);
    inet_pton(AF_INET, kHost, &address.sin_addr);
    if (connect(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) != 0) {
        close(fd);
        return false;
    }
    const std::string request = std::string("GET ") + path +
                                " HTTP/1.0\r\nHost: " + kHost +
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

}  // namespace station
