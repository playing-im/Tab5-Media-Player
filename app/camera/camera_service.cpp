/* SPDX-License-Identifier: MIT */
#include "camera_service.hpp"

#ifdef ESP_PLATFORM

#include "bsp.h"
#include "camera/csi_camera.hpp"
#include "screens/camera_screen.hpp"
#include "lvgl.hpp"
#include "screen_manager.hpp"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "harness.h"

#include <cstdint>
#include <cstring>
#include <cstdio>

extern "C" int harness_write(const void *data, size_t len);

namespace {
constexpr const char *kTAG = "camera";
constexpr uint8_t kSc202csAddr = 0x36;
constexpr uint16_t kRegChipIdH = 0x3107;
constexpr uint16_t kRegChipIdL = 0x3108;

bool read_reg(i2c_master_dev_handle_t dev, uint16_t reg, uint8_t *value) {
    const uint8_t addr[2] = {(uint8_t)(reg >> 8), (uint8_t)(reg & 0xff)};
    return i2c_master_transmit_receive(dev, addr, sizeof(addr), value, 1, 100) == ESP_OK;
}

struct SnapTaskContext {
    SemaphoreHandle_t done = nullptr;
    uint8_t *jpeg = nullptr;
    size_t jpeg_len = 0;
    bool ok = false;
    char error[64] = {};
};

void snap_task(void *arg) {
    // Run the body in a scope so local C++ destructors execute before
    // vTaskDelete() kills the task (FreeRTOS does not unwind C++).
    auto run = [](void *arg) {
        auto *ctx = static_cast<SnapTaskContext *>(arg);
        CsiCamera camera;
        std::string error;
        if (!camera.open(&error)) {
            std::strncpy(ctx->error, error.c_str(), sizeof(ctx->error) - 1);
            ctx->ok = false;
        } else {
            uint8_t *jpeg = nullptr;
            size_t len = 0;
            ctx->ok = camera.snapshot(&jpeg, &len, &error);
            camera.close();
            if (ctx->ok) {
                ctx->jpeg = jpeg;
                ctx->jpeg_len = len;
            } else {
                std::strncpy(ctx->error, error.c_str(), sizeof(ctx->error) - 1);
            }
        }
        xSemaphoreGive(ctx->done);
    };
    run(arg);
    vTaskDelete(nullptr);
}

void b64_put(char *out, const uint8_t *p, int n) {
    static const char b64[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const uint32_t v = ((uint32_t)p[0] << 16) | ((uint32_t)(n > 1 ? p[1] : 0) << 8) |
                       (n > 2 ? p[2] : 0);
    out[0] = b64[(v >> 18) & 63];
    out[1] = b64[(v >> 12) & 63];
    out[2] = n > 1 ? b64[(v >> 6) & 63] : '=';
    out[3] = n > 2 ? b64[v & 63] : '=';
}

bool run_stream_snap() {
    auto *ctx = new SnapTaskContext{};
    ctx->done = xSemaphoreCreateBinary();
    if (!ctx->done) {
        delete ctx;
        harness_reply("ERR camera snap no sem");
        return true;
    }
    const BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(
        snap_task, "cam_snap", 8192, ctx, 4, nullptr, 0,
        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (ok != pdPASS) {
        vSemaphoreDelete(ctx->done);
        delete ctx;
        harness_reply("ERR camera snap task");
        return true;
    }
    if (xSemaphoreTake(ctx->done, pdMS_TO_TICKS(15000)) != pdTRUE) {
        // The snapshot task still owns `ctx` if it has not finished; leaking
        // this small context is safer than freeing it under a running task.
        harness_reply("ERR camera snap timeout");
        return true;
    }
    if (!ctx->ok) {
        harness_reply("ERR camera snap %s", ctx->error[0] ? ctx->error : "timeout");
        vSemaphoreDelete(ctx->done);
        delete ctx;
        return true;
    }
    harness_reply("OK camera snap %u", (unsigned)ctx->jpeg_len);
    // Stream raw base64 lines with the same "#D <b64>" / "#END <bytes>"
    // protocol as the panel `snap` command (960 raw bytes per line).
    const size_t raw_chunk = 768;
    char line[3 + (raw_chunk / 3) * 4 + 2];
    for (size_t off = 0; off < ctx->jpeg_len; off += raw_chunk) {
        const size_t n = ctx->jpeg_len - off < raw_chunk ? ctx->jpeg_len - off : raw_chunk;
        size_t cols = 0;
        for (size_t i = 0; i < n; i += 3) {
            const int take = (int)(n - i < 3 ? n - i : 3);
            b64_put(line + 3 + cols, ctx->jpeg + off + i, take);
            cols += 4;
        }
        line[0] = '#'; line[1] = 'D'; line[2] = ' ';
        line[3 + cols] = '\n';
        harness_write(line, 3 + cols + 1);
    }
    harness_reply("END %u", (unsigned)ctx->jpeg_len);
    heap_caps_free(ctx->jpeg);
    vSemaphoreDelete(ctx->done);
    delete ctx;
    return true;
}

bool camera_cmd(int argc, const char *const *argv, void *) {
    if (argc < 2) {
        harness_reply("ERR camera probe|preview|stop|snap");
        return true;
    }
    if (std::strcmp(argv[1], "preview") == 0) {
        lv_lock();
        lv_async_call([] {
            screen_manager.push(std::make_shared<CameraScreen>());
        });
        lv_unlock();
        harness_reply("OK camera preview");
        return true;
    }
    if (std::strcmp(argv[1], "stop") == 0) {
        lv_lock();
        lv_async_call([] { screen_manager.pop(); });
        lv_unlock();
        harness_reply("OK camera stop");
        return true;
    }
    if (std::strcmp(argv[1], "snap") == 0) {
        return run_stream_snap();
    }
    if (std::strcmp(argv[1], "probe") != 0) {
        harness_reply("ERR camera probe|preview|stop|snap");
        return true;
    }
    csi_camera_clock_init();
    i2c_master_bus_handle_t bus = bsp_bus_get_i2c_handle(0);
    if (!bus) {
        ESP_LOGE(kTAG, "internal I2C bus unavailable");
        harness_reply("ERR camera no i2c bus");
        return true;
    }
    const esp_err_t probe = i2c_master_probe(bus, kSc202csAddr, 100);
    if (probe != ESP_OK) {
        ESP_LOGW(kTAG, "no sensor at 0x%02x: %s", kSc202csAddr, esp_err_to_name(probe));
        harness_reply("ERR camera no sensor at 0x%02x (%s)", kSc202csAddr,
                      esp_err_to_name(probe));
        return true;
    }
    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = kSc202csAddr,
        .scl_speed_hz = 400000,
        .scl_wait_us = 0,
        .flags = {},
    };
    i2c_master_dev_handle_t dev = nullptr;
    esp_err_t err = i2c_master_bus_add_device(bus, &cfg, &dev);
    if (err != ESP_OK) {
        harness_reply("ERR camera add device (%s)", esp_err_to_name(err));
        return true;
    }
    uint8_t id_h = 0, id_l = 0;
    const bool ok_h = read_reg(dev, kRegChipIdH, &id_h);
    const bool ok_l = read_reg(dev, kRegChipIdL, &id_l);
    i2c_master_bus_rm_device(dev);
    if (!ok_h || !ok_l) {
        harness_reply("ERR camera id read failed h=%d l=%d", ok_h ? 1 : 0, ok_l ? 1 : 0);
        return true;
    }
    const uint16_t chip_id = (uint16_t)((id_h << 8) | id_l);
    ESP_LOGI(kTAG, "sensor probe: SCCB 0x%02x chip id=0x%04x", kSc202csAddr, chip_id);
    harness_reply("OK camera probe addr=0x%02x id=0x%04x", kSc202csAddr, chip_id);
    return true;
}

bool camera_scan_cmd(int argc, const char *const *argv, void *) {
    (void)argc;
    (void)argv;
    csi_camera_clock_init();
    i2c_master_bus_handle_t bus = bsp_bus_get_i2c_handle(0);
    if (!bus) {
        harness_reply("ERR camera no i2c bus");
        return true;
    }
    char found[160] = {};
    for (uint8_t addr = 0x08; addr < 0x78; addr++) {
        if (i2c_master_probe(bus, addr, 20) == ESP_OK) {
            char buf[8];
            snprintf(buf, sizeof(buf), "%02x,", addr);
            strncat(found, buf, sizeof(found) - strlen(found) - 1);
        }
    }
    harness_reply("OK camera scan %s", found[0] ? found : "none");
    return true;
}
}  // namespace

void camera_service_start() {
    harness_register("camera", camera_cmd, nullptr);
    harness_register("camerascan", camera_scan_cmd, nullptr);
}

#else  // !ESP_PLATFORM

void camera_service_start() {}

#endif  // ESP_PLATFORM
