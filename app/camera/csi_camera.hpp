/* SPDX-License-Identifier: MIT */
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

// Sets up the Tab5 camera's 24 MHz CAM_MCLK on GPIO36 (idempotent).
bool csi_camera_clock_init();

#ifdef ESP_PLATFORM

// Minimal V4L2 capture wrapper for the onboard SC2356 (SC202CS-compatible)
// MIPI-CSI sensor through esp_video (CSI + ISP, RGB565 output).
class CsiCamera {
public:
    struct Frame {
        const uint8_t *data = nullptr;
        size_t length = 0;
        size_t bytesperline = 0;
        void *ctx = nullptr;
        int index = -1;
    };

    CsiCamera() = default;
    ~CsiCamera() { close(); }
    CsiCamera(const CsiCamera &) = delete;
    CsiCamera &operator=(const CsiCamera &) = delete;

    bool open(std::string *error = nullptr);
    void close();
    bool streaming() const { return streaming_; }
    int width() const { return width_; }
    int height() const { return height_; }
    size_t frame_bytes() const { return (size_t)width_ * height_ * 2; }
    uint32_t pixel_format() const { return pixel_format_; }

    // Dequeue one frame (timeout in ms); call release() when done reading it.
    bool dequeue(Frame *out, int timeout_ms = 300);
    void release(const Frame &frame);

    // Capture one frame and encode it to JPEG (via the shared image_codec
    // JPEG engine). On success *jpeg is a PSRAM buffer the caller frees with
    // heap_caps_free(); returns false on capture or encode failure.
    bool snapshot(uint8_t **jpeg = nullptr, size_t *jpeg_len = nullptr,
                  std::string *error = nullptr);

private:
    static constexpr int kMaxBuffers = 3;
    int fd_ = -1;
    void *buffers_[kMaxBuffers] = {};
    size_t buffer_lengths_[kMaxBuffers] = {};
    uint32_t buffer_count_ = 0;
    int width_ = 0;
    int height_ = 0;
    uint32_t bytesperline_ = 0;
    uint32_t pixel_format_ = 0;
    bool streaming_ = false;
    bool counted_ = false;
};

#endif  // ESP_PLATFORM
