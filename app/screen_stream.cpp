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
#include "eco_screen.hpp"
#include "greet.hpp"
#include "lvgl.hpp"
#include "settings.hpp"
#include "station_client.hpp"
#include "imgf_encoder.h"
#include "imgf_jpege.h"
#include "media/psram_allocator.hpp"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "live/live_stats.hpp"

#include "heap_info.hpp"

#if defined(ESP_PLATFORM) && defined(CONFIG_FREERTOS_USE_TRACE_FACILITY) && \
    defined(CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS)
#define SCREEN_STREAM_CPU_STATS 1
#include "freertos/idf_additions.h"
#endif

#ifdef ESP_PLATFORM
#include "driver/temperature_sensor.h"
#endif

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
constexpr size_t kReadRequestBytes = 4096;
constexpr size_t kMaxDisplayBodyBytes = 1024;
constexpr size_t kMaxGreetBodyBytes = 2048;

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
    std::string method;
    std::string path;
    std::string body;
    std::string content_type;
    std::string transfer_encoding;
    int fps = kDefaultFps;
    int quality = kDefaultQuality;
};

size_t body_limit_for_path(const std::string &path) {
    if (path == "/greet/play" || path == "/greet/stop") return kMaxGreetBodyBytes;
    return kMaxDisplayBodyBytes;
}

// Extract a header value by case-insensitive header name, anchored at line
// starts so a value containing "content-type:" cannot spoof another header.
std::string header_value(const char *buf, size_t header_bytes, const std::string &name_lower) {
    const std::string headers(buf, header_bytes);
    std::string lower = headers;
    for (auto &ch : lower) ch = (char)std::tolower((unsigned char)ch);
    size_t line_end = lower.find("\r\n");
    while (line_end != std::string::npos && line_end + 2 < lower.size()) {
        const size_t line_start = line_end + 2;
        const size_t next = lower.find("\r\n", line_start);
        if (next == line_start) break;  // blank line: end of headers
        if (lower.compare(line_start, name_lower.size(), name_lower) == 0 &&
            line_start + name_lower.size() < lower.size() &&
            lower[line_start + name_lower.size()] == ':') {
            size_t value_start = line_start + name_lower.size() + 1;
            size_t value_end = next == std::string::npos ? headers.size() : next;
            while (value_start < value_end &&
                   (headers[value_start] == ' ' || headers[value_start] == '\t')) value_start++;
            while (value_end > value_start &&
                   (headers[value_end - 1] == ' ' || headers[value_end - 1] == '\t')) value_end--;
            return headers.substr(value_start, value_end - value_start);
        }
        line_end = next;
    }
    return {};
}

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
    req.method = text.substr(0, sp1);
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

void send_json(int fd, int code, const char *reason, const std::string &body) {
    const std::string head = "HTTP/1.1 " + std::to_string(code) + " " + reason +
                             "\r\nContent-Type: application/json\r\nContent-Length: " +
                             std::to_string(body.size()) +
                             "\r\nConnection: close\r\nCache-Control: no-store\r\n\r\n";
    send_str(fd, head);
    send_str(fd, body);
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

enum class RequestReadResult { Ok, Closed, TooLarge };

// Read headers plus a bounded optional body. The old request-line-only reader
// discarded a POST body when it arrived in the same recv() as the headers.
// SO_RCVTIMEO still bounds every wait on the single listener.
RequestReadResult read_request(int fd, char *buf, size_t capacity,
                               size_t &body_offset, size_t &body_length) {
    size_t used = 0;
    body_offset = 0;
    body_length = 0;
    for (;;) {
        if (body_offset > 0 && used >= body_offset + body_length) {
            buf[used] = '\0';
            return RequestReadResult::Ok;
        }
        if (used + 1 >= capacity) return RequestReadResult::TooLarge;
        const ssize_t n = recv(fd, buf + used, capacity - 1 - used, 0);
        if (n <= 0) return RequestReadResult::Closed;
        used += (size_t)n;
        buf[used] = '\0';
        if (body_offset == 0) {
            char *end = strstr(buf, "\r\n\r\n");
            if (!end) continue;
            body_offset = (size_t)(end - buf) + 4;
            std::string headers(buf, body_offset);
            for (auto &ch : headers) ch = (char)std::tolower((unsigned char)ch);
            const size_t at = headers.find("\r\ncontent-length:");
            if (at != std::string::npos) {
                size_t pos = at + strlen("\r\ncontent-length:");
                while (pos < headers.size() && (headers[pos] == ' ' || headers[pos] == '\t')) pos++;
                char *number_end = nullptr;
                const unsigned long long value = std::strtoull(headers.c_str() + pos, &number_end, 10);
                const size_t max_body = body_limit_for_path(parse_request(buf).path);
                if (number_end == headers.c_str() + pos || value > max_body) {
                    return RequestReadResult::TooLarge;
                }
                body_length = (size_t)value;
            }
            if (body_offset + body_length >= capacity) return RequestReadResult::TooLarge;
        }
    }
}

std::string display_status(bool with_success) {
    lv_lock();
    const bool ready = eco_screen::is_ready();
    const bool active = eco_screen::is_active();
    const bool off = eco_screen::is_screen_off();
    const std::string body =
        std::string("{") + (with_success ? "\"success\":true," : "") +
        "\"ready\":" + (ready ? "true" : "false") +
        ",\"eco\":" + (active ? "true" : "false") +
        ",\"enabled\":" + (eco_screen::is_enabled() ? "true" : "false") +
        ",\"brightness\":" + std::to_string(eco_screen::brightness()) +
        ",\"restore_brightness\":" + std::to_string(eco_screen::restore_brightness()) +
        ",\"screen_off\":" + (off ? "true" : "false") +
        ",\"sleeping\":" + (off ? "true" : "false") +
        ",\"fading\":" + (eco_screen::is_fading() ? "true" : "false") +
        ",\"timeout_ms\":" + std::to_string(eco_screen::timeout_ms()) +
        ",\"idle_ms\":" + std::to_string(eco_screen::idle_ms()) +
        ",\"clock_valid\":" + (eco_screen::is_clock_valid() ? "true" : "false") +
        ",\"keep_awake\":" + (eco_screen::is_keep_awake() ? "true" : "false") +
        ",\"night_only\":" + (eco_screen::is_night_only() ? "true" : "false") +
        ",\"no_clock_allow_off\":" + (eco_screen::is_no_clock_allow_off() ? "true" : "false") + "}";
    lv_unlock();
    return body;
}

struct FlatField {
    std::string key;
    std::string raw;
};

// ── /stats: long-run measurement counters ──────────────────────────────────

#ifdef SCREEN_STREAM_CPU_STATS
// Idle-fraction between consecutive /stats polls, per core. The runtime
// counter is the esp_timer's microseconds (RUN_TIME_STATS_USING_ESP_TIMER),
// so delta counter / delta wall time is the idle fraction directly.
constexpr int kStatsCores = 2;  // ESP32-P4

bool cpu_idle_pct(float *out_core0, float *out_core1, int64_t *window_ms) {
    static int64_t s_prev_poll_us = 0;
    static configRUN_TIME_COUNTER_TYPE s_prev_idle[kStatsCores] = {0, 0};

    TaskStatus_t status;
    configRUN_TIME_COUNTER_TYPE idle[kStatsCores] = {0, 0};
    for (int core = 0; core < kStatsCores; core++) {
        const TaskHandle_t idle_task = xTaskGetIdleTaskHandleForCore(core);
        if (!idle_task) return false;
        vTaskGetInfo(idle_task, &status, pdFALSE, eInvalid);
        idle[core] = status.ulRunTimeCounter;
    }

    const int64_t now = esp_timer_get_time();
    if (s_prev_poll_us == 0 || now <= s_prev_poll_us) {
        s_prev_poll_us = now;
        for (int core = 0; core < kStatsCores; core++) s_prev_idle[core] = idle[core];
        return false;
    }
    const int64_t window_us = now - s_prev_poll_us;
    float pct[kStatsCores] = {0, 0};
    for (int core = 0; core < kStatsCores; core++) {
        const configRUN_TIME_COUNTER_TYPE delta =
            idle[core] >= s_prev_idle[core] ? idle[core] - s_prev_idle[core] : 0;
        pct[core] = 100.0f * static_cast<float>(delta) / static_cast<float>(window_us);
        if (pct[core] < 0.0f) pct[core] = 0.0f;
        if (pct[core] > 100.0f) pct[core] = 100.0f;
    }
    s_prev_poll_us = now;
    for (int core = 0; core < kStatsCores; core++) s_prev_idle[core] = idle[core];
    *out_core0 = pct[0];
    *out_core1 = pct[1];
    *window_ms = window_us / 1000;
    return true;
}
#endif

#ifdef ESP_PLATFORM
bool device_temp_c(float *out_celsius) {
    static temperature_sensor_handle_t s_sensor = nullptr;
    static bool s_failed = false;
    if (s_failed) return false;
    if (!s_sensor) {
        temperature_sensor_config_t config = TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80);
        if (temperature_sensor_install(&config, &s_sensor) != ESP_OK || !s_sensor) {
            s_failed = true;
            return false;
        }
        if (temperature_sensor_enable(s_sensor) != ESP_OK) {
            temperature_sensor_uninstall(s_sensor);
            s_sensor = nullptr;
            s_failed = true;
            return false;
        }
    }
    return temperature_sensor_get_celsius(s_sensor, out_celsius) == ESP_OK;
}
#endif

std::string stats_body() {
    const live_stats::Snapshot stream = live_stats::snapshot();
    std::string body = "{\"stream\":{";
    body += "\"active\":" + std::string(stream.active ? "true" : "false");
    body += ",\"width\":" + std::to_string(stream.width);
    body += ",\"height\":" + std::to_string(stream.height);
    body += ",\"fps\":" + std::to_string(stream.fps);
    body += ",\"video_presented\":" + std::to_string(stream.video_presented);
    body += ",\"video_dropped\":" + std::to_string(stream.video_dropped);
    body += ",\"video_late\":" + std::to_string(stream.video_late);
    body += ",\"max_video_late_us\":" + std::to_string(stream.max_video_late_us);
    body += ",\"audio_presented\":" + std::to_string(stream.audio_presented);
    body += ",\"audio_dropped\":" + std::to_string(stream.audio_dropped);
    body += ",\"last_video_pts_us\":" + std::to_string(stream.last_video_pts_us);
    body += ",\"last_audio_pts_us\":" + std::to_string(stream.last_audio_pts_us);
    body += ",\"av_drift_us\":" + std::to_string(stream.av_drift_us);
    body += ",\"session_elapsed_us\":" + std::to_string(stream.session_elapsed_us);
    body += "},\"heap\":{";
#ifdef ESP_PLATFORM
    body += "\"internal_free\":" + std::to_string(heap_internal_free());
    body += ",\"internal_largest\":" + std::to_string(heap_internal_largest());
    body += ",\"psram_free\":" + std::to_string(heap_psram_free());
    body += ",\"psram_largest\":" +
            std::to_string(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
#else
    body += "\"internal_free\":0,\"internal_largest\":0,\"psram_free\":0,\"psram_largest\":0";
#endif
    body += "},\"cpu\":{";
#ifdef SCREEN_STREAM_CPU_STATS
    float idle0 = 0, idle1 = 0;
    int64_t window_ms = 0;
    if (cpu_idle_pct(&idle0, &idle1, &window_ms)) {
        char core0[16], core1[16];
        snprintf(core0, sizeof(core0), "%.1f", static_cast<double>(idle0));
        snprintf(core1, sizeof(core1), "%.1f", static_cast<double>(idle1));
        body += std::string("\"idle0_pct\":") + core0;
        body += ",\"idle1_pct\":" + std::string(core1);
        body += ",\"window_ms\":" + std::to_string(window_ms);
    } else {
        body += "\"idle0_pct\":null,\"idle1_pct\":null,\"window_ms\":0";
    }
#else
    body += "\"idle0_pct\":null,\"idle1_pct\":null,\"window_ms\":0";
#endif
    body += "},\"temp_c\":";
#ifdef ESP_PLATFORM
    float celsius = 0;
    if (device_temp_c(&celsius)) {
        char temp[16];
        snprintf(temp, sizeof(temp), "%.1f", static_cast<double>(celsius));
        body += temp;
    } else {
        body += "null";
    }
#else
    body += "null";
#endif
    body += ",\"uptime_s\":" + std::to_string(esp_timer_get_time() / 1000000);
    body += ",\"greet\":" + greet::statusObjectJson();
    body += "}";
    return body;
}
bool json_space(char ch) {
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

bool valid_json_number(const std::string &token) {
    size_t pos = 0;
    if (pos < token.size() && token[pos] == '-') pos++;
    if (pos >= token.size()) return false;
    if (token[pos] == '0') {
        pos++;
    } else if (token[pos] >= '1' && token[pos] <= '9') {
        while (pos < token.size() && token[pos] >= '0' && token[pos] <= '9') pos++;
    } else {
        return false;
    }
    if (pos < token.size() && token[pos] == '.') {
        pos++;
        const size_t start = pos;
        while (pos < token.size() && token[pos] >= '0' && token[pos] <= '9') pos++;
        if (pos == start) return false;
    }
    if (pos < token.size() && (token[pos] == 'e' || token[pos] == 'E')) {
        pos++;
        if (pos < token.size() && (token[pos] == '+' || token[pos] == '-')) pos++;
        const size_t start = pos;
        while (pos < token.size() && token[pos] >= '0' && token[pos] <= '9') pos++;
        if (pos == start) return false;
    }
    return pos == token.size();
}

bool parse_json_string(const std::string &text, size_t &pos, std::string &raw) {
    if (pos >= text.size() || text[pos] != '"') return false;
    const size_t start = pos++;
    while (pos < text.size()) {
        const unsigned char ch = (unsigned char)text[pos++];
        if (ch == '"') {
            raw = text.substr(start, pos - start);
            return true;
        }
        if (ch < 0x20) return false;
        if (ch != '\\') continue;
        if (pos >= text.size()) return false;
        const char escape = text[pos++];
        if (escape == 'u') {
            if (pos + 4 > text.size()) return false;
            for (size_t i = 0; i < 4; i++) {
                const char hex = text[pos + i];
                if (!std::isxdigit((unsigned char)hex)) return false;
            }
            pos += 4;
        } else if (escape != '"' && escape != '\\' && escape != '/' &&
                   escape != 'b' && escape != 'f' && escape != 'n' &&
                   escape != 'r' && escape != 't') {
            return false;
        }
    }
    return false;
}

// Decode only the keys we read. Unknown keys may contain valid JSON escapes;
// they are never mapped onto a known field unless the decoded text matches.
std::string decode_key(const std::string &raw) {
    std::string out;
    for (size_t i = 1; i + 1 < raw.size(); i++) {
        char ch = raw[i];
        if (ch != '\\' || i + 2 >= raw.size()) {
            out.push_back(ch);
            continue;
        }
        const char escape = raw[++i];
        if (escape == 'n' || escape == 'r' || escape == 't' || escape == 'b' ||
            escape == 'f' || escape == 'u') {
            // Escaped known command names are not produced by the Portal;
            // preserve a non-matching marker rather than guessing unicode.
            out.push_back('\x01');
            if (escape == 'u') i += 4;
        } else {
            out.push_back(escape);
        }
    }
    return out;
}

// Strict, flat JSON object parser: no nesting, arrays or trailing bytes. This
// is intentionally smaller than a general JSON dependency, but rejects a key
// hidden inside a nested object instead of acting on it via substring search.
bool parse_flat_json(const std::string &body, std::vector<FlatField> &fields) {
    size_t pos = 0;
    auto skip_ws = [&]() {
        while (pos < body.size() && json_space(body[pos])) pos++;
    };
    skip_ws();
    if (pos >= body.size() || body[pos++] != '{') return false;
    skip_ws();
    if (pos < body.size() && body[pos] == '}') {
        pos++;
        skip_ws();
        return pos == body.size();
    }
    for (;;) {
        skip_ws();
        std::string raw_key;
        if (!parse_json_string(body, pos, raw_key)) return false;
        skip_ws();
        if (pos >= body.size() || body[pos++] != ':') return false;
        skip_ws();
        if (pos >= body.size()) return false;
        std::string raw_value;
        if (body[pos] == '"') {
            if (!parse_json_string(body, pos, raw_value)) return false;
        } else {
            if (body[pos] == '{' || body[pos] == '[') return false;
            const size_t start = pos;
            while (pos < body.size() && body[pos] != ',' && body[pos] != '}') pos++;
            size_t end = pos;
            while (end > start && json_space(body[end - 1])) end--;
            raw_value = body.substr(start, end - start);
            if (raw_value.empty() || raw_value.find_first_of(" \t\r\n") != std::string::npos) {
                return false;
            }
            if (raw_value != "true" && raw_value != "false" && raw_value != "null" &&
                !valid_json_number(raw_value)) {
                return false;
            }
        }
        fields.push_back({decode_key(raw_key), raw_value});
        skip_ws();
        if (pos >= body.size()) return false;
        if (body[pos] == ',') {
            pos++;
            continue;
        }
        if (body[pos] != '}') return false;
        pos++;
        skip_ws();
        return pos == body.size();
    }
}

bool json_field(const std::vector<FlatField> &fields, const char *key, std::string &raw) {
    bool found = false;
    for (const auto &field : fields) {
        if (field.key == key) {
            raw = field.raw;
            found = true;
        }
    }
    return found;
}

bool parse_bool_field(const std::vector<FlatField> &fields, const char *key,
                      bool &present, bool &value, std::string &error) {
    std::string raw;
    present = json_field(fields, key, raw);
    if (!present) return true;
    if (raw == "true") value = true;
    else if (raw == "false") value = false;
    else {
        error = std::string(key) + " must be a boolean";
        return false;
    }
    return true;
}

void display_error(int fd, int code, const char *reason, const std::string &error) {
    send_json(fd, code, reason, "{\"success\":false,\"error\":\"" + error + "\"}");
}

void handle_display_eco(int fd, const Request &req) {
    std::vector<FlatField> fields;
    if (!parse_flat_json(req.body, fields)) {
        display_error(fd, 400, "Bad Request", "json parse error");
        return;
    }
    bool has_on = false, on = false;
    bool has_force = false, force = false;
    bool has_wake = false, wake = false;
    bool has_night = false, night_only = false;
    bool has_no_clock = false, no_clock_allow_off = false;
    bool has_restore = false, restore = false;
    std::string error;
    if (!parse_bool_field(fields, "on", has_on, on, error) ||
        !parse_bool_field(fields, "force", has_force, force, error) ||
        !parse_bool_field(fields, "wake", has_wake, wake, error) ||
        !parse_bool_field(fields, "night_only", has_night, night_only, error) ||
        !parse_bool_field(fields, "no_clock_allow_off", has_no_clock, no_clock_allow_off, error) ||
        !parse_bool_field(fields, "restore_defaults", has_restore, restore, error)) {
        display_error(fd, 400, "Bad Request", error);
        return;
    }
    std::string timeout_raw;
    const bool has_timeout = json_field(fields, "timeout_ms", timeout_raw);
    if (!has_on && !has_force && !has_wake && !has_night && !has_no_clock &&
        !has_restore && !has_timeout) {
        display_error(fd, 400, "Bad Request", "a display setting or action is required");
        return;
    }
    uint32_t timeout_ms = 0;
    if (has_timeout) {
        char *end = nullptr;
        const long long value = std::strtoll(timeout_raw.c_str(), &end, 10);
        if (!end || end == timeout_raw.c_str() || *end != '\0' || value < 0 ||
            value > 7200000LL || value % 1000 != 0) {
            display_error(fd, 400, "Bad Request", "timeout_ms must be 0..7200000 in whole seconds");
            return;
        }
        timeout_ms = (uint32_t)value;
    }
    if (force && wake) {
        display_error(fd, 400, "Bad Request", "force and wake cannot both be true");
        return;
    }
    if (force && has_on && !on) {
        display_error(fd, 400, "Bad Request", "force requires eco to be enabled");
        return;
    }

    lv_lock();
    if (!eco_screen::is_ready()) {
        lv_unlock();
        display_error(fd, 503, "Service Unavailable", "display eco is still initializing");
        return;
    }
    // Reject a force that cannot hold before mutating any other setting. A
    // restore may re-enable Eco first, but a keep-awake hold always wins.
    if (force && !(has_on ? on : (restore || eco_screen::is_enabled()))) {
        lv_unlock();
        display_error(fd, 409, "Conflict", "eco must be enabled to force screen off");
        return;
    }
    if (force && eco_screen::is_keep_awake()) {
        lv_unlock();
        display_error(fd, 409, "Conflict", "display is held awake by the active screen");
        return;
    }
    if (restore) {
        settings_set_eco_enabled(true);
        settings_set_screen_timeout_s(1800);
        settings_set_eco_night_only(true);
        settings_set_eco_no_clock_allow_off(false);
        eco_screen::activity();
    }
    if (has_timeout) settings_set_screen_timeout_s(timeout_ms / 1000u);
    if (has_night) settings_set_eco_night_only(night_only);
    if (has_no_clock) settings_set_eco_no_clock_allow_off(no_clock_allow_off);
    if (has_on) settings_set_eco_enabled(on);
    if (wake) eco_screen::activity();
    bool force_failed = false;
    if (force && !(eco_screen::force_screen_off() || eco_screen::is_screen_off())) {
        force_failed = true;
    }
    const esp_err_t commit_result = settings_commit();
    lv_unlock();
    if (commit_result != ESP_OK) {
        display_error(fd, 500, "Internal Server Error",
                      std::string("settings commit failed: ") + esp_err_to_name(commit_result));
        return;
    }
    if (force_failed) {
        display_error(fd, 409, "Conflict", "eco must be enabled and no keep-awake hold may be active");
        return;
    }
    send_json(fd, 200, "OK", display_status(true));
}

bool display_write_allowed(const sockaddr_in &client) {
    if (ntohl(client.sin_addr.s_addr) == INADDR_LOOPBACK) return true;
    in_addr station_addr = {};
    if (inet_pton(AF_INET, station::host(), &station_addr) != 1) return false;
    return client.sin_addr.s_addr == station_addr.s_addr;
}

// ── /greet/*: remote greeting open / stop / status ──────────────────────────
//
// HTTP handler runs on the screen_stream listener task, never on the LVGL
// thread. It validates method, allowlist, content type and flat JSON here,
// then delegates state changes to greet::requestPlay/requestStop which only
// flip mutex-guarded state and enqueue lv_async_call work for the LVGL thread.

std::string greet_json_escape(const std::string &text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (const unsigned char ch : text) {
        switch (ch) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            default:
                if (ch < 0x20) {
                    static const char hex[] = "0123456789abcdef";
                    out += "\\u00";
                    out.push_back(hex[(ch >> 4) & 0xF]);
                    out.push_back(hex[ch & 0xF]);
                } else {
                    out.push_back(static_cast<char>(ch));
                }
                break;
        }
    }
    return out;
}

void greet_error(int fd, int code, const char *reason, const std::string &error_code,
                 const std::string &message) {
    send_json(fd, code, reason,
              "{\"ok\":false,\"error\":\"" + error_code + "\",\"message\":\"" +
                  greet_json_escape(message) + "\"}");
}

bool greet_content_type_ok(const std::string &content_type) {
    if (content_type.empty()) return true;  // lenient: missing Content-Type allowed
    std::string media = content_type;
    const size_t semi = media.find(';');
    if (semi != std::string::npos) media = media.substr(0, semi);
    auto is_ws = [](char ch) { return ch == ' ' || ch == '\t'; };
    while (!media.empty() && is_ws(media.front())) media.erase(media.begin());
    while (!media.empty() && is_ws(media.back())) media.pop_back();
    for (auto &ch : media) ch = (char)std::tolower((unsigned char)ch);
    return media == "application/json";
}

bool hex4(const std::string &text, size_t pos, uint32_t &out) {
    out = 0;
    for (size_t i = 0; i < 4; i++) {
        const char ch = text[pos + i];
        out <<= 4;
        if (ch >= '0' && ch <= '9') out |= (uint32_t)(ch - '0');
        else if (ch >= 'a' && ch <= 'f') out |= (uint32_t)(ch - 'a' + 10);
        else if (ch >= 'A' && ch <= 'F') out |= (uint32_t)(ch - 'A' + 10);
        else return false;
    }
    return true;
}

// Decode a FlatField string token (raw includes the surrounding quotes) into
// a plain UTF-8 string. Rejects non-string tokens, lone surrogates and NUL.
bool decode_json_string_token(const std::string &raw, std::string &out) {
    if (raw.size() < 2 || raw.front() != '"' || raw.back() != '"') return false;
    out.clear();
    for (size_t i = 1; i + 1 < raw.size(); i++) {
        const char ch = raw[i];
        if (ch != '\\') {
            out.push_back(ch);
            continue;
        }
        if (i + 2 >= raw.size()) return false;
        const char esc = raw[++i];
        switch (esc) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u': {
                uint32_t cp = 0;
                if (i + 5 >= raw.size() || !hex4(raw, i + 1, cp)) return false;
                i += 4;
                if (cp == 0 || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
                if (cp < 0x80) {
                    out.push_back((char)cp);
                } else if (cp < 0x800) {
                    out.push_back((char)(0xC0 | (cp >> 6)));
                    out.push_back((char)(0x80 | (cp & 0x3F)));
                } else {
                    out.push_back((char)(0xE0 | (cp >> 12)));
                    out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
                    out.push_back((char)(0x80 | (cp & 0x3F)));
                }
                break;
            }
            default: return false;
        }
    }
    return true;
}

bool valid_request_label(const std::string &value, size_t max_bytes) {
    if (value.empty() || value.size() > max_bytes) return false;
    for (const unsigned char ch : value) {
        if (ch < 0x20 || ch == 0x7F) return false;
    }
    return true;
}

void handle_greet_play(int fd, const Request &req) {
    if (!req.transfer_encoding.empty()) {
        greet_error(fd, 400, "Bad Request", "unsupported_transfer_encoding",
                    "send Content-Length, not Transfer-Encoding");
        return;
    }
    if (!greet_content_type_ok(req.content_type)) {
        greet_error(fd, 400, "Bad Request", "invalid_content_type",
                    "Content-Type must be application/json when present");
        return;
    }
    std::vector<FlatField> fields;
    if (!parse_flat_json(req.body, fields)) {
        greet_error(fd, 400, "Bad Request", "json_parse_error",
                    "body must be a flat JSON object ({} is valid)");
        return;
    }
    for (const auto &field : fields) {
        if (field.key != "kind" && field.key != "request_id") {
            greet_error(fd, 400, "Bad Request", "unknown_field",
                        "only kind and request_id are accepted");
            return;
        }
    }
    std::string kind = "manual";
    std::string kind_raw;
    if (json_field(fields, "kind", kind_raw)) {
        if (!decode_json_string_token(kind_raw, kind) ||
            (kind != "tts" && kind != "expression" && kind != "manual")) {
            greet_error(fd, 400, "Bad Request", "invalid_kind",
                        "kind must be tts, expression or manual");
            return;
        }
    }
    std::string request_id;
    std::string id_raw;
    if (json_field(fields, "request_id", id_raw)) {
        if (!decode_json_string_token(id_raw, request_id) ||
            request_id.size() > 64) {
            greet_error(fd, 400, "Bad Request", "invalid_request_id",
                        "request_id must be a printable string of at most 64 bytes");
            return;
        }
        for (const unsigned char ch : request_id) {
            if (ch < 0x20 || ch == 0x7F) {
                greet_error(fd, 400, "Bad Request", "invalid_request_id",
                            "request_id must not contain control characters");
                return;
            }
        }
    }

    const greet::PlayOutcome outcome = greet::requestPlay(kind, request_id);
    switch (outcome.status) {
        case greet::PlayStatus::Started:
        case greet::PlayStatus::AlreadyActive:
            send_json(fd, 200, "OK", outcome.body_json);
            return;
        case greet::PlayStatus::BusyGreeting:
        case greet::PlayStatus::BusyStream:
            send_json(fd, 409, "Conflict", outcome.body_json);
            return;
        case greet::PlayStatus::Unavailable:
            send_json(fd, 503, "Service Unavailable", outcome.body_json);
            return;
    }
}

void handle_greet_stop(int fd, const Request &req) {
    if (!req.transfer_encoding.empty()) {
        greet_error(fd, 400, "Bad Request", "unsupported_transfer_encoding",
                    "send Content-Length, not Transfer-Encoding");
        return;
    }
    std::string reason = "http_stop";
    if (!req.body.empty()) {
        if (!greet_content_type_ok(req.content_type)) {
            greet_error(fd, 400, "Bad Request", "invalid_content_type",
                        "Content-Type must be application/json when present");
            return;
        }
        std::vector<FlatField> fields;
        if (!parse_flat_json(req.body, fields)) {
            greet_error(fd, 400, "Bad Request", "json_parse_error",
                        "body must be a flat JSON object when non-empty");
            return;
        }
        for (const auto &field : fields) {
            if (field.key != "reason") {
                greet_error(fd, 400, "Bad Request", "unknown_field",
                            "only reason is accepted on /greet/stop");
                return;
            }
        }
        std::string reason_raw;
        if (json_field(fields, "reason", reason_raw)) {
            if (!decode_json_string_token(reason_raw, reason) ||
                !valid_request_label(reason, 64)) {
                greet_error(fd, 400, "Bad Request", "invalid_reason",
                            "reason must be a non-empty printable string of at most 64 bytes");
                return;
            }
        }
    }
    send_json(fd, 200, "OK", greet::requestStop(reason));
}

void handle_client(int fd, const sockaddr_in &client) {
    char buf[kReadRequestBytes];
    buf[0] = '\0';
    size_t body_offset = 0;
    size_t body_length = 0;
    const RequestReadResult read = read_request(fd, buf, sizeof(buf), body_offset, body_length);
    if (read == RequestReadResult::Closed) return;
    if (read == RequestReadResult::TooLarge) {
        display_error(fd, 413, "Payload Too Large", "request headers or body too large");
        return;
    }

    Request req = parse_request(buf);
    req.body.assign(buf + body_offset, body_length);
    req.content_type = header_value(buf, body_offset, "content-type");
    req.transfer_encoding = header_value(buf, body_offset, "transfer-encoding");
    if (req.path == "/display/status") {
        if (req.method != "GET") display_error(fd, 405, "Method Not Allowed", "GET required");
        else send_json(fd, 200, "OK", display_status(false));
    } else if (req.path == "/display/eco") {
        if (req.method != "POST") display_error(fd, 405, "Method Not Allowed", "POST required");
        else if (!display_write_allowed(client)) {
            display_error(fd, 403, "Forbidden", "display writes are limited to the station host");
        } else handle_display_eco(fd, req);
    } else if (req.path == "/screen.jpg") {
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
        send_json(fd, 200, "OK", body);
    } else if (req.path == "/stats") {
        if (req.method != "GET") display_error(fd, 405, "Method Not Allowed", "GET required");
        else send_json(fd, 200, "OK", stats_body());
    } else if (req.path == "/greet/play") {
        if (req.method != "POST") {
            greet_error(fd, 405, "Method Not Allowed", "method_not_allowed", "POST required");
        } else if (!display_write_allowed(client)) {
            greet_error(fd, 403, "Forbidden", "forbidden",
                        "greet play is limited to the station host");
        } else handle_greet_play(fd, req);
    } else if (req.path == "/greet/stop") {
        if (req.method != "POST") {
            greet_error(fd, 405, "Method Not Allowed", "method_not_allowed", "POST required");
        } else if (!display_write_allowed(client)) {
            greet_error(fd, 403, "Forbidden", "forbidden",
                        "greet stop is limited to the station host");
        } else handle_greet_stop(fd, req);
    } else if (req.path == "/greet/status") {
        if (req.method != "GET") {
            greet_error(fd, 405, "Method Not Allowed", "method_not_allowed", "GET required");
        } else {
            send_json(fd, 200, "OK", greet::statusEnvelopeJson());
        }
    } else {
        send_error(fd, 404, "Not Found",
                   "Try /screen.jpg, /screen.mjpeg, /screen/info, /display/status, /display/eco, "
                   "/greet/play, /greet/stop, /greet/status or /stats.\n");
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
    ESP_LOGI(kTag, "screen stream on port %u (/screen.jpg, /screen.mjpeg, /display/status, /display/eco)", (unsigned)kPort);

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
        handle_client(cfd, client);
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
    // /display/eco persists settings through NVS. ESP-IDF's flash cache-off
    // path requires the calling task's stack in internal RAM, so this listener
    // must not use an SPIRAM stack (it crashed on the first forced write).
    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        listener_task, "screen_stream", 8192, nullptr, 2, nullptr, tskNO_AFFINITY,
        MALLOC_CAP_8BIT);
#else
    const BaseType_t created =
        xTaskCreate(listener_task, "screen_stream", 8192, nullptr, 2, nullptr);
#endif
    if (created != pdPASS) {
        ESP_LOGW(kTag, "screen stream task failed to start");
    }
}

}  // namespace screen_stream
