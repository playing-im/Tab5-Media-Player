/* SPDX-License-Identifier: MIT */
#include "screen_stream.hpp"

#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "bsp.h"
#include "bsp_harness.h"
#include "lvgl.hpp"
#include "imgf_encoder.h"
#include "imgf_jpege.h"
#include "media/psram_allocator.hpp"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#ifdef ESP_PLATFORM
#include "wifi_manager.hpp"
#endif
#ifndef ESP_PLATFORM
#include <signal.h>
#endif

namespace screen_stream {
namespace {

const char *kTag = "screen_stream";

constexpr int kDefaultQuality = 80;
constexpr int kDefaultFps = 8;
constexpr int kMaxFps = 15;
constexpr size_t kReadRequestBytes = 2048;

// ── capture: the panel's shown image → JPEG, one row at a time ─────────────

struct RowSource {
    int y;
    bsp_size_t size;
    bsp_pixel_format_t fmt;
    size_t row_bytes;
    bool swap_rb;
    esp_err_t err;
};

// LVGL keeps RGB888 as B,G,R in memory; the encoder wants R,G,B (the same
// swap harness_capture.c does).
void swap_rb(uint8_t *row, int w) {
    for (int x = 0; x < w; x++, row += 3) {
        const uint8_t t = row[0];
        row[0] = row[2];
        row[2] = t;
    }
}

int row_source_read(void *user, void *dst, size_t n) {
    auto *s = static_cast<RowSource *>(user);
    if (n != s->row_bytes || s->y >= s->size.height) return -1;
    const bsp_rect_t area = { { 0, s->y }, { s->size.width, 1 } };
    s->err = bsp_harness_display_read(area, dst);
    if (s->err != ESP_OK) return -1;
    if (s->swap_rb) swap_rb(static_cast<uint8_t *>(dst), s->size.width);
    s->y++;
    return (int)n;
}

imgf_pixfmt_t to_imgf(bsp_pixel_format_t f) {
    switch (f) {
        case BSP_PIXEL_FORMAT_L8:
            return IMGF_PIX_GRAY8;
        case BSP_PIXEL_FORMAT_RGB888:
            return IMGF_PIX_RGB888;
        default:
            return IMGF_PIX_RGB565;
    }
}

// The JPEG buffer is tens of KB per frame (720×1280 at q80 is ~70 KB) and
// lives in PSRAM — the internal heap is what the video decoders need.
using JpegBuffer = PsramVector<uint8_t>;

int buffer_sink_write(void *user, const void *data, size_t n) {
    auto *out = static_cast<JpegBuffer *>(user);
    const auto *bytes = static_cast<const uint8_t *>(data);
    out->insert(out->end(), bytes, bytes + n);
    return (int)n;
}

esp_err_t capture_jpeg(JpegBuffer &out, int quality) {
    if (!(bsp_display_get_caps() & BSP_DISPLAY_CAP_READBACK)) return ESP_ERR_NOT_SUPPORTED;

    const bsp_size_t size = bsp_display_get_size();
    const bsp_pixel_format_t fmt = bsp_display_get_pixel_format();
    RowSource src = {};
    src.size = size;
    src.fmt = fmt;
    src.row_bytes = (size_t)size.width * bsp_pixel_format_bytes(fmt);
    src.swap_rb = fmt == BSP_PIXEL_FORMAT_RGB888;

    std::vector<uint8_t> row(src.row_bytes);
    out.clear();

    imgf_jpege_opts_t opts = {};
    opts.quality = quality;
    opts.subsample = IMGF_JPEG_SUBSAMPLE_DEFAULT;
    // The encoder's block buffer runs to tens of KB — PSRAM here too
    // (imgf_alloc's own default caps are PSRAM); its small staging buffer
    // stays internal inside imgf_jpege (imgf_alloc_internal).
    opts.alloc_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    imgf_err_t ierr = IMGF_OK;
    imgf_encoder_t *enc = imgf_jpege_create((uint16_t)size.width, (uint16_t)size.height,
                                            to_imgf(fmt), &opts, &ierr);
    if (!enc) return ierr == IMGF_ERR_OOM ? ESP_ERR_NO_MEM : ESP_FAIL;

    esp_err_t err = ESP_OK;
    // Same lock the harness takes: the renderer must not flush mid-read.
    lv_lock();
    imgf_sink_t sink = { buffer_sink_write, &out };
    ierr = imgf_encoder_bind_sink(enc, sink);
    if (ierr == IMGF_OK) {
        imgf_stream_t stream = { row_source_read, &src, nullptr };
        ierr = imgf_encoder_encode_stream(enc, stream, row.data(), nullptr);
    }
    lv_unlock();
    if (src.err != ESP_OK) err = src.err;
    else if (ierr != IMGF_OK) err = ierr == IMGF_ERR_OOM ? ESP_ERR_NO_MEM : ESP_FAIL;

    imgf_encoder_destroy(enc);
    return err;
}

// ── HTTP ──────────────────────────────────────────────────────────────────

bool send_all(int fd, const void *data, size_t len) {
    const auto *p = static_cast<const uint8_t *>(data);
    while (len > 0) {
        const ssize_t n = send(fd, p, len, 0);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return false;
        }
        p += n;
        len -= (size_t)n;
    }
    return true;
}

bool send_str(int fd, const std::string &s) { return send_all(fd, s.data(), s.size()); }

// A parsed request line: path (without query) + the query values we know.
struct Request {
    std::string path;
    int fps = kDefaultFps;
    int quality = kDefaultQuality;
};

int query_int(const std::string &query, const char *key, int fallback) {
    const std::string needle = std::string(key) + "=";
    size_t pos = query.find(needle);
    if (pos == std::string::npos) return fallback;
    pos += needle.size();
    char *end = nullptr;
    const long value = std::strtol(query.c_str() + pos, &end, 10);
    if (end == query.c_str() + pos) return fallback;
    return (int)value;
}

Request parse_request(const char *line) {
    Request req;
    // "GET /screen.mjpeg?fps=10&quality=80 HTTP/1.1"
    std::string text(line);
    const size_t sp1 = text.find(' ');
    if (sp1 == std::string::npos) return req;
    const size_t sp2 = text.find(' ', sp1 + 1);
    std::string target = text.substr(sp1 + 1, sp2 == std::string::npos ? std::string::npos : sp2 - sp1 - 1);
    const size_t q = target.find('?');
    std::string query;
    if (q != std::string::npos) {
        query = target.substr(q + 1);
        target = target.substr(0, q);
    }
    // Query keys are case-insensitive enough: lowercase the query.
    for (auto &ch : query) ch = (char)std::tolower((unsigned char)ch);
    req.path = target;
    req.fps = query_int(query, "fps", kDefaultFps);
    if (req.fps < 1) req.fps = 1;
    if (req.fps > kMaxFps) req.fps = kMaxFps;
    req.quality = query_int(query, "quality", kDefaultQuality);
    if (req.quality < 1) req.quality = 1;
    if (req.quality > 100) req.quality = 100;
    return req;
}

void send_error(int fd, int code, const char *reason, const std::string &body) {
    const std::string response = "HTTP/1.1 " + std::to_string(code) + " " + reason +
                                 "\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Length: " +
                                 std::to_string(body.size()) +
                                 "\r\nConnection: close\r\nCache-Control: no-store\r\n\r\n" + body;
    send_str(fd, response);
}

void send_single_jpeg(int fd, const Request &req) {
    JpegBuffer jpeg;
    const esp_err_t err = capture_jpeg(jpeg, req.quality);
    if (err == ESP_ERR_NOT_SUPPORTED) {
        send_error(fd, 501, "Not Implemented",
                   "This panel has no readback (BSP_DISPLAY_CAP_READBACK); the screen cannot be captured.\n");
        return;
    }
    if (err != ESP_OK) {
        send_error(fd, 503, "Service Unavailable",
                   std::string("Screen capture failed: ") + esp_err_to_name(err) + "\n");
        return;
    }
    const std::string head =
        "HTTP/1.1 200 OK\r\nContent-Type: image/jpeg\r\nContent-Length: " +
        std::to_string(jpeg.size()) +
        "\r\nConnection: close\r\nCache-Control: no-store\r\n\r\n";
    send_str(fd, head);
    send_all(fd, jpeg.data(), jpeg.size());
}

void stream_mjpeg(int fd, const Request &req) {
    if (!(bsp_display_get_caps() & BSP_DISPLAY_CAP_READBACK)) {
        send_error(fd, 501, "Not Implemented",
                   "This panel has no readback (BSP_DISPLAY_CAP_READBACK); the screen cannot be captured.\n");
        return;
    }

    const std::string head =
        "HTTP/1.1 200 OK\r\nContent-Type: multipart/x-mixed-replace; boundary=frame\r\n"
        "Connection: close\r\nCache-Control: no-store\r\nPragma: no-cache\r\n\r\n";
    if (!send_str(fd, head)) return;

    const TickType_t period = pdMS_TO_TICKS(1000 / req.fps);
    TickType_t last = xTaskGetTickCount();
    JpegBuffer jpeg;
    for (;;) {
        if (capture_jpeg(jpeg, req.quality) != ESP_OK) return;
        std::string part = "--frame\r\nContent-Type: image/jpeg\r\nContent-Length: " +
                           std::to_string(jpeg.size()) + "\r\n\r\n";
        if (!send_str(fd, part)) return;
        if (!send_all(fd, jpeg.data(), jpeg.size())) return;
        if (!send_str(fd, "\r\n")) return;

        // Pace: the loop's own cost (readback sweep + JPEG encode) is what
        // decides the real frame rate; this only stops it spinning faster
        // than the client asked for.
        const TickType_t next = last + period;
        const TickType_t now = xTaskGetTickCount();
        if ((int32_t)(next - now) > 0) {
            vTaskDelay(next - now);
            last = next;
        } else {
            last = now;
        }
    }
}

// Read the request line only — the client may send the request line and the
// headers in separate segments, and a client that sends nothing must not hold
// the single listener. The socket's SO_RCVTIMEO bounds the wait.
bool read_request_line(int fd, char *buf, size_t capacity) {
    size_t used = 0;
    while (used + 1 < capacity) {
        const ssize_t n = recv(fd, buf + used, capacity - 1 - used, 0);
        if (n <= 0) break;
        used += (size_t)n;
        buf[used] = '\0';
        if (memchr(buf, '\n', used)) break;
    }
    if (used == 0) return false;
    char *eol = strchr(buf, '\n');
    if (eol) *eol = '\0';
    const size_t len = strlen(buf);
    if (len > 0 && buf[len - 1] == '\r') buf[len - 1] = '\0';
    return buf[0] != '\0';
}

void handle_client(int fd) {
    char buf[kReadRequestBytes];
    buf[0] = '\0';
    // Only the request line matters: "METHOD target HTTP/1.x".
    if (!read_request_line(fd, buf, sizeof(buf))) return;

    const Request req = parse_request(buf);
    if (req.path == "/screen.jpg") {
        send_single_jpeg(fd, req);
    } else if (req.path == "/screen.mjpeg") {
        stream_mjpeg(fd, req);
    } else if (req.path == "/screen/info") {
        const bsp_size_t size = bsp_display_get_size();
        const bool readable = (bsp_display_get_caps() & BSP_DISPLAY_CAP_READBACK) != 0;
        const std::string body = "{\"width\":" + std::to_string(size.width) +
                                 ",\"height\":" + std::to_string(size.height) +
                                 ",\"readback\":" + (readable ? "true" : "false") +
                                 ",\"port\":" + std::to_string(kPort) + "}\n";
        const std::string head = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                                 std::to_string(body.size()) +
                                 "\r\nConnection: close\r\nCache-Control: no-store\r\n\r\n";
        send_str(fd, head);
        send_str(fd, body);
    } else {
        send_error(fd, 404, "Not Found",
                   "Try GET /screen.jpg, /screen.mjpeg or /screen/info.\n");
    }
}

void set_socket_timeout(int fd, int option, int seconds) {
    timeval tv = {};
    tv.tv_sec = seconds;
    setsockopt(fd, SOL_SOCKET, option, &tv, sizeof(tv));
}

int open_listener() {
    const int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) return -1;
    const int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons(kPort);
    if (bind(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) != 0 || listen(fd, 2) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

#ifdef ESP_PLATFORM
// The Wi-Fi backend calls esp_netif_init() inside Manager::bring_up() (when
// the radio is switched on, not at boot), and bring_up() runs before the
// manager's state leaves Off. Probing esp_netif before that — e.g.
// esp_netif_get_handle_from_ifkey() — would post an IPC to a tcpip thread
// that does not exist yet, so wait on the manager's public state instead.
bool network_stack_ready() {
    return wifi::manager().status().state != wifi::State::Off;
}
#endif

void listener_task(void *) {
    int fd = -1;
    bool warned = false;
    while (fd < 0) {
        bool ready = true;
#ifdef ESP_PLATFORM
        ready = network_stack_ready();
#endif
        if (ready) fd = open_listener();
        if (fd < 0) {
            if (!warned) {
                ESP_LOGW(kTag, "screen stream: waiting for the network stack (%s) — retrying",
                         std::strerror(errno));
                warned = true;
            }
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }
    ESP_LOGI(kTag, "screen stream on port %u (/screen.jpg, /screen.mjpeg)", (unsigned)kPort);

    for (;;) {
        sockaddr_in client = {};
        socklen_t client_len = sizeof(client);
        const int cfd = accept(fd, reinterpret_cast<sockaddr *>(&client), &client_len);
        if (cfd < 0) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        // A client that connects and says nothing, or stops reading the
        // stream, must not hold the single listener forever.
        set_socket_timeout(cfd, SO_RCVTIMEO, 5);
        set_socket_timeout(cfd, SO_SNDTIMEO, 10);
#ifndef ESP_PLATFORM
        const int one = 1;
        setsockopt(cfd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
        handle_client(cfd);
        close(cfd);
    }
}

}  // namespace

void start() {
    static bool started = false;
    if (started) return;
    started = true;
#ifndef ESP_PLATFORM
    signal(SIGPIPE, SIG_IGN);
#endif
#ifdef ESP_PLATFORM
    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        listener_task, "screen_stream", 8192, nullptr, 2, nullptr, tskNO_AFFINITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t created =
        xTaskCreate(listener_task, "screen_stream", 8192, nullptr, 2, nullptr);
#endif
    if (created != pdPASS) {
        ESP_LOGW(kTag, "screen stream task failed to start");
    }
}

}  // namespace screen_stream
