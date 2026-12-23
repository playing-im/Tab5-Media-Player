/* SPDX-License-Identifier: MIT */
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace station {
inline constexpr const char *kHost = "192.168.31.242";
inline constexpr uint16_t kPort = 5090;

// The station's address as this build resolves it: the fixed LAN pair on the
// device, or TAB5_STATION_HOST / TAB5_STATION_PORT on the simulator.
const char *host();
uint16_t port();

// Why a station call ended the way it did. "Station unavailable" on the
// shelf is shown for every one of these, so the device logs which one it
// was: the host refusing the port and the host not answering at all are
// very different problems.
enum class CallStatus {
    Ok,
    Refused,      // the host answered: nothing is listening on that port
    Timeout,      // no answer within the deadline: host down, filtered, Wi-Fi lost
    Unreachable,  // the network cannot route to the host
    HttpError,    // connected, but the answer was not 200/202
};
const char *call_status_name(CallStatus status);

bool http_call(const char *method, const char *path, const char *body,
               std::string *response, CallStatus *status = nullptr);

// Connect with a deadline. A blocking connect() to an unreachable host
// retries for the TCP timeout (tens of seconds), which pins the calling
// task - and its stack - for that long; a polling caller would then pile up
// blocked probes. Returns false when the deadline passes.
bool connect_with_timeout(int fd, const char *host, uint16_t port, int timeout_s,
                           CallStatus *status = nullptr);

// GET a binary body directly into a caller-owned buffer (e.g. PSRAM), avoiding
// a large temporary allocation on the internal heap.
bool http_get_binary(const char *path, uint8_t *dest, size_t capacity,
                     size_t *written, int timeout_seconds = 10);

// Stream a GET body chunk by chunk to on_chunk. The callback returns false
// to abort early. timeout_seconds covers the header wait (TTS synthesis can
// take several seconds) and each read.
bool http_stream_binary(const char *path,
                        const std::function<bool(uint8_t *, size_t)> &on_chunk,
                        int timeout_seconds = 10);
}
