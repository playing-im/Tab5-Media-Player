/* SPDX-License-Identifier: MIT */
#include "csi_camera.hpp"
#ifdef ESP_PLATFORM

#include "bsp.h"
#include "driver/i2c_master.h"
#include "driver/ledc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <cstring>

namespace {
constexpr const char *kTAG = "csi_camera";
constexpr gpio_num_t kCamMclk = GPIO_NUM_36;
constexpr uint8_t kSc202csAddr = 0x36;
constexpr uint16_t kRegChipIdH = 0x3107;
constexpr uint16_t kRegChipIdL = 0x3108;
constexpr uint16_t kRegBlcTargetH = 0x3907;
constexpr uint16_t kRegBlcTargetL = 0x3908;
constexpr uint16_t kChipIdSc202cs = 0xeb52;
bool s_clock_started = false;
bool s_video_initialized = false;
int s_open_count = 0;
}  // namespace

bool csi_camera_clock_init() {
    if (s_clock_started) return true;
    if (!bsp_bus_get_i2c_handle(0)) return false;
    // Display backlight owns LEDC timer0/channel0; timer1/channel1 drives the
    // camera's 24 MHz master clock. Both low-speed timers share PLL_F80M
    // (the BSP's DSI backlight timer is pinned to it for this reason).
    ledc_timer_config_t timer = {};
    timer.speed_mode = LEDC_LOW_SPEED_MODE;
    timer.duty_resolution = LEDC_TIMER_1_BIT;
    timer.timer_num = LEDC_TIMER_1;
    timer.freq_hz = 24000000;
    timer.clk_cfg = LEDC_USE_PLL_DIV_CLK;
    esp_err_t err = ledc_timer_config(&timer);
    if (err != ESP_OK) {
        ESP_LOGE(kTAG, "ledc_timer_config: %s", esp_err_to_name(err));
        return false;
    }
    ledc_channel_config_t channel = {};
    channel.gpio_num = kCamMclk;
    channel.speed_mode = LEDC_LOW_SPEED_MODE;
    channel.channel = LEDC_CHANNEL_1;
    channel.intr_type = LEDC_INTR_DISABLE;
    channel.timer_sel = LEDC_TIMER_1;
    channel.duty = 1;
    channel.hpoint = 0;
    err = ledc_channel_config(&channel);
    if (err != ESP_OK) {
        ESP_LOGE(kTAG, "ledc_channel_config: %s", esp_err_to_name(err));
        return false;
    }
    s_clock_started = true;
    ESP_LOGI(kTAG, "CAM_MCLK started: 24 MHz on GPIO%d", (int)kCamMclk);
    return true;
}

#include "esp_video_device.h"
#include "esp_video_init.h"
#include "esp_video_ioctl.h"
#include "linux/videodev2.h"
#include "media/image_codec.hpp"

#include <errno.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <unistd.h>

namespace {
constexpr uint32_t kSccbFreq = 400000;
constexpr uint32_t kWidth = 1280;
constexpr uint32_t kHeight = 720;

bool read_reg(i2c_master_dev_handle_t dev, uint16_t reg, uint8_t *value) {
    const uint8_t addr[2] = {(uint8_t)(reg >> 8), (uint8_t)(reg & 0xff)};
    return i2c_master_transmit_receive(dev, addr, sizeof(addr), value, 1, 50) == ESP_OK;
}

bool write_reg(i2c_master_dev_handle_t dev, uint16_t reg, uint8_t value) {
    const uint8_t buf[3] = {(uint8_t)(reg >> 8), (uint8_t)(reg & 0xff), value};
    return i2c_master_transmit(dev, buf, sizeof(buf), 50) == ESP_OK;
}

// ESP32-P4 revisions below 3.0 have no ISP black-level correction, so the
// SC202CS pedestal stays in the RAW data and gives a pink cast. Move the
// pedestal to zero in the sensor (same workaround as M5Tab5's BSP).
void clear_legacy_black_level() {
    i2c_master_bus_handle_t bus = bsp_bus_get_i2c_handle(0);
    if (!bus) return;
    i2c_device_config_t cfg = {};
    cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    cfg.device_address = kSc202csAddr;
    cfg.scl_speed_hz = kSccbFreq;
    i2c_master_dev_handle_t dev = nullptr;
    if (i2c_master_bus_add_device(bus, &cfg, &dev) != ESP_OK) return;
    uint8_t id_h = 0, id_l = 0;
    if (read_reg(dev, kRegChipIdH, &id_h) && read_reg(dev, kRegChipIdL, &id_l)) {
        const uint16_t id = (uint16_t)((id_h << 8) | id_l);
        if (id == kChipIdSc202cs) {
            uint8_t high = 0;
            if (read_reg(dev, kRegBlcTargetH, &high)) {
                const uint8_t new_high = (uint8_t)(high & 0xe0);
                if (write_reg(dev, kRegBlcTargetH, new_high) &&
                    write_reg(dev, kRegBlcTargetL, 0x00)) {
                    ESP_LOGI(kTAG, "SC202CS legacy P4 black level target -> 0");
                }
            }
        } else {
            ESP_LOGW(kTAG, "sensor id 0x%04x, skipping legacy BLC tweak", id);
        }
    }
    i2c_master_bus_rm_device(dev);
}

bool ensure_video_initialized() {
    if (s_video_initialized) return true;
    if (!csi_camera_clock_init()) return false;
    i2c_master_bus_handle_t bus = bsp_bus_get_i2c_handle(0);
    if (!bus) return false;
    esp_video_init_sccb_config_t sccb = {};
    sccb.init_sccb = false;
    sccb.i2c_handle = bus;
    sccb.freq = kSccbFreq;
    esp_video_init_csi_config_t csi = {};
    csi.sccb_config = sccb;
    csi.reset_pin = GPIO_NUM_NC;
    csi.pwdn_pin = GPIO_NUM_NC;
    csi.dont_init_ldo = true;
    esp_video_init_config_t config = {};
    config.csi = &csi;
    const esp_err_t err = esp_video_init_with_flags(
        &config, ESP_VIDEO_INIT_FLAGS_ISP | ESP_VIDEO_INIT_FLAGS_MIPI_CSI);
    if (err != ESP_OK) {
        ESP_LOGE(kTAG, "esp_video_init failed: %s", esp_err_to_name(err));
        return false;
    }
    s_video_initialized = true;
    clear_legacy_black_level();
    return true;
}
}  // namespace

bool CsiCamera::open(std::string *error) {
    if (fd_ >= 0) return true;
    if (!ensure_video_initialized()) {
        if (error) *error = "video init failed";
        return false;
    }
    s_open_count++;
    counted_ = true;
    fd_ = ::open(ESP_VIDEO_MIPI_CSI_DEVICE_NAME, O_RDONLY);
    if (fd_ < 0) {
        if (error) *error = std::string("open ") + ESP_VIDEO_MIPI_CSI_DEVICE_NAME + ": " + strerror(errno);
        ESP_LOGE(kTAG, "open camera: %s", strerror(errno));
        close();
        return false;
    }

    struct timeval timeout = {.tv_sec = 0, .tv_usec = 200000};
    ioctl(fd_, VIDIOC_S_DQBUF_TIMEOUT, &timeout);

    struct v4l2_format format = {};
    format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(fd_, VIDIOC_G_FMT, &format) != 0) {
        if (error) *error = "VIDIOC_G_FMT failed";
        close();
        return false;
    }
    ESP_LOGI(kTAG, "sensor format: %ux%u fmt=0x%08x bytesperline=%u size=%u",
             format.fmt.pix.width, format.fmt.pix.height, format.fmt.pix.pixelformat,
             format.fmt.pix.bytesperline, format.fmt.pix.sizeimage);
    if (format.fmt.pix.pixelformat != V4L2_PIX_FMT_RGB565) {
        format.fmt.pix.width = kWidth;
        format.fmt.pix.height = kHeight;
        format.fmt.pix.pixelformat = V4L2_PIX_FMT_RGB565;
        format.fmt.pix.field = V4L2_FIELD_NONE;
        if (ioctl(fd_, VIDIOC_S_FMT, &format) != 0) {
            if (error) *error = "VIDIOC_S_FMT RGB565 failed";
            ESP_LOGE(kTAG, "set RGB565 failed: %s", strerror(errno));
            close();
            return false;
        }
        ESP_LOGI(kTAG, "set format RGB565: %ux%u", format.fmt.pix.width, format.fmt.pix.height);
    }
    width_ = (int)format.fmt.pix.width;
    height_ = (int)format.fmt.pix.height;
    bytesperline_ = format.fmt.pix.bytesperline;
    pixel_format_ = format.fmt.pix.pixelformat;

    struct v4l2_requestbuffers req = {};
    req.count = 2;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_MMAP;
    if (ioctl(fd_, VIDIOC_REQBUFS, &req) != 0 || req.count == 0) {
        ESP_LOGE(kTAG, "REQBUFS failed: %s (psram free=%u largest=%u)", strerror(errno),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
        if (error) *error = "VIDIOC_REQBUFS failed";
        close();
        return false;
    }
    buffer_count_ = req.count < kMaxBuffers ? req.count : kMaxBuffers;
    for (uint32_t i = 0; i < buffer_count_; i++) {
        struct v4l2_buffer buf = {};
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;
        if (ioctl(fd_, VIDIOC_QUERYBUF, &buf) != 0) {
            if (error) *error = "VIDIOC_QUERYBUF failed";
            close();
            return false;
        }
        void *mapped = mmap(nullptr, buf.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, buf.m.offset);
        if (mapped == MAP_FAILED) {
            if (error) *error = "mmap failed";
            close();
            return false;
        }
        buffers_[i] = mapped;
        buffer_lengths_[i] = buf.length;
        if (ioctl(fd_, VIDIOC_QBUF, &buf) != 0) {
            if (error) *error = "VIDIOC_QBUF failed";
            close();
            return false;
        }
    }
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(fd_, VIDIOC_STREAMON, &type) != 0) {
        if (error) *error = "VIDIOC_STREAMON failed";
        ESP_LOGE(kTAG, "STREAMON: %s", strerror(errno));
        close();
        return false;
    }
    streaming_ = true;
    ESP_LOGI(kTAG, "streaming %dx%d RGB565, %u buffers", width_, height_, (unsigned)buffer_count_);
    return true;
}

void CsiCamera::close() {
    if (fd_ >= 0) {
        if (streaming_) {
            int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            ioctl(fd_, VIDIOC_STREAMOFF, &type);
            streaming_ = false;
        }
        for (uint32_t i = 0; i < buffer_count_; i++) {
            if (buffers_[i]) {
                munmap(buffers_[i], buffer_lengths_[i]);
                buffers_[i] = nullptr;
                buffer_lengths_[i] = 0;
            }
        }
        struct v4l2_requestbuffers req = {};
        req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        req.memory = V4L2_MEMORY_MMAP;
        req.count = 0;
        ioctl(fd_, VIDIOC_REQBUFS, &req);
        ::close(fd_);
        fd_ = -1;
    }
    buffer_count_ = 0;
    if (counted_) {
        counted_ = false;
        if (--s_open_count == 0) {
            // esp_video's ISP/CSI device setup keeps ~3 MB of PSRAM after the
            // file is closed; tear it down so repeated snapshots and other
            // screens get the memory back. The next open re-initializes it.
            const esp_err_t err = esp_video_deinit_with_flags(
                ESP_VIDEO_INIT_FLAGS_ISP | ESP_VIDEO_INIT_FLAGS_MIPI_CSI);
            if (err != ESP_OK) {
                ESP_LOGW(kTAG, "esp_video deinit: %s", esp_err_to_name(err));
            }
            s_video_initialized = false;
        }
    }
}

bool CsiCamera::dequeue(Frame *out, int timeout_ms) {
    (void)timeout_ms;
    if (fd_ < 0 || !streaming_ || !out) return false;
    struct v4l2_buffer buf = {};
    buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    buf.memory = V4L2_MEMORY_MMAP;
    if (ioctl(fd_, VIDIOC_DQBUF, &buf) != 0) {
        if (errno != EAGAIN) ESP_LOGW(kTAG, "DQBUF: %s", strerror(errno));
        return false;
    }
    out->data = (const uint8_t *)buffers_[buf.index];
    out->length = buf.bytesused ? buf.bytesused : buffer_lengths_[buf.index];
    out->bytesperline = bytesperline_;
    out->ctx = this;
    out->index = (int)buf.index;
    return true;
}

void CsiCamera::release(const Frame &frame) {
    if (fd_ < 0 || frame.index < 0) return;
    struct v4l2_buffer buf = {};
    buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    buf.memory = V4L2_MEMORY_MMAP;
    buf.index = (uint32_t)frame.index;
    ioctl(fd_, VIDIOC_QBUF, &buf);
}

namespace {
void noop_release(uint8_t *) {}
}  // namespace

bool CsiCamera::snapshot(uint8_t **jpeg, size_t *jpeg_len, std::string *error) {
    if (jpeg) *jpeg = nullptr;
    if (jpeg_len) *jpeg_len = 0;
    if (fd_ < 0 || !streaming_) {
        if (error) *error = "camera not streaming";
        return false;
    }
    // Let auto-exposure/white-balance and the ISP pipeline settle before
    // grabbing the still; the very first frames after STREAMON are black.
    for (int i = 0; i < 45; i++) {
        Frame warm;
        if (dequeue(&warm)) release(warm);
        else vTaskDelay(pdMS_TO_TICKS(10));
    }
    Frame stale;
    if (dequeue(&stale)) release(stale);
    Frame frame;
    if (!dequeue(&frame)) {
        if (error) *error = "no frame";
        return false;
    }
    const size_t stride = bytesperline_ ? bytesperline_ : (uint32_t)width_ * 2;
    const size_t frame_bytes = stride * (size_t)height_;
    if (!frame.data || frame.length < frame_bytes) {
        release(frame);
        if (error) *error = "short frame";
        return false;
    }
    // Encode straight out of the dequeued V4L2 mmap frame and return it to
    // the driver afterwards; a full-frame PSRAM copy is 1.8 MB we cannot
    // spare alongside the CSI/ISP buffers on a second capture.
    ImagePixels pixels;
    pixels.data = const_cast<uint8_t *>(frame.data);
    pixels.width = (uint16_t)width_;
    pixels.height = (uint16_t)height_;
    pixels.stride = (uint32_t)stride;
    pixels.bytes = frame_bytes;
    pixels.rgb888 = false;
    pixels.release = noop_release;  // V4L2 owns the mmap buffer

    const size_t capacity = image_encode_bound(pixels.width, pixels.height);
    uint8_t *out = static_cast<uint8_t *>(
        heap_caps_aligned_alloc(64, capacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!out) {
        release(frame);
        if (error) *error = "no memory for snapshot";
        return false;
    }
    size_t jpeg_bytes = 0;
    const bool ok = image_encode_into(pixels, out, capacity, &jpeg_bytes);
    // Snapshots are occasional; release the JPEG engine's PSRAM so repeated
    // preview/snapshot sessions do not fragment the camera buffer space.
    image_encoder_release();
    release(frame);
    if (!ok || jpeg_bytes == 0) {
        heap_caps_free(out);
        if (error) *error = "JPEG encode failed";
        return false;
    }
    ESP_LOGI(kTAG, "snapshot encoded: %dx%d JPEG %u bytes", width_, height_,
             (unsigned)jpeg_bytes);
    if (jpeg) *jpeg = out;
    else heap_caps_free(out);
    if (jpeg_len) *jpeg_len = jpeg_bytes;
    return true;
}

#endif  // ESP_PLATFORM
