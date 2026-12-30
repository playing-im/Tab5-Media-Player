/* SPDX-License-Identifier: MIT */

#pragma once

#include "live/live_stream_protocol.hpp"
#include "screen_manager.hpp"
#include "widgets.hpp"
#include "watching_loader.hpp"
#include "bsp_types.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>

struct VideoInsets;

class LiveStreamScreen : public NavigationScreen {
public:
    explicit LiveStreamScreen(std::string title = {}, bool story = false,
                              uint32_t loader_accent = 0xF59E0B, bool greeting = false);
    ~LiveStreamScreen() override;
    void build() override;
    void onEnter() override;
    void onExit() override;

    bool isGreeting() const { return greeting_; }
    // LVGL thread only: non-owning pointer to the entered LiveStreamScreen.
    static LiveStreamScreen *activeInstance();
    // LVGL thread only: idempotently schedule pop of THIS screen (back to the
    // exact prior screen_manager stack entry, never a stack reset/load).
    void scheduleGreetingPop(const std::string &reason);

private:
    enum class UiMode : uint8_t { Hidden, Bars, Settings };
    enum class StreamState : uint8_t { Offline, Listening, Connecting, Playing, Ended, Error };
    enum class SlotState : uint8_t { Free, Receiving, Queued, Pump, Presented };

    static constexpr std::size_t kSlots = 8;
    static constexpr std::size_t kSlotBytes = 512 * 1024;
    static constexpr std::size_t kAudioSlots = 64;
    static constexpr std::size_t kAudioSlotBytes =
        (live_stream::kPcmSampleRate / 1000) * 20 * live_stream::kPcmChannels *
        (live_stream::kPcmBits / 8);

    struct Slot {
        LiveStreamScreen *owner = nullptr;
        uint8_t *data = nullptr;
        int index = 0;
        std::atomic<SlotState> state{ SlotState::Free };
    };

    struct VideoPacket {
        int slot = -1;
        std::size_t len = 0;
        int64_t due_us = 0;
        uint32_t generation = 0;
        uint64_t pts_us = 0;
    };

    struct AudioPacket {
        int slot = -1;
        std::size_t len = 0;
        int64_t due_us = 0;
        uint32_t generation = 0;
        uint64_t pts_us = 0;
    };

    struct Reset {
        uint32_t generation = 0;
    };

    bool openOverlay();
    bool openStreamForCodec(bool h264);
    void closeOverlay();
    void buildUi();
    void buildTopBar(lv_obj_t *parent);
    void buildBottomBar(lv_obj_t *parent);
    lv_obj_t *buildPanel(lv_obj_t *screen);
    void rotate(bsp_rotation_t rotation);
    void setMode(UiMode mode);
    void requestMode(UiMode mode);
    void setPaused(bool paused);
    void sendControl(bool paused);
    VideoInsets insets() const;
    void tick();
    void tickGreeting();
    void refresh();
    void showStartError(const std::string &message);

    bool startStream(std::string *error);
    void stopStream();
    int openListener(std::string *error);
    static void rxMain(void *arg);
    static void pumpMain(void *arg);
    static void audioMain(void *arg);
    void rxLoop();
    void pumpLoop();
    void audioLoop();
    bool serveClient(int fd);
    bool readExact(int fd, void *data, std::size_t bytes);
    bool discardPayload(uint32_t bytes);
    bool readPayloadText(int fd, uint32_t bytes, std::string *out);
    bool receiveVideo(const live_stream::PacketHeader &header);
    bool receiveAudio(const live_stream::PacketHeader &header);
    bool acquireSlot(int64_t due_us, int *slot);
    bool acquireAudioSlot(int64_t due_us, int *slot);
    void dropOldest();
    void dropOldestAudio();
    void beginGeneration(StreamState state);
    void releaseSlot(int slot);
    void releaseAudioSlot(int slot);
    static void releaseFrame(void *ctx);
    void closeClient();
    void setError(const std::string &message);
    std::string streamError() const;
    void resetLoaderState();
    void setLoaderVisible(bool visible);
    void repaintLastFrame();

    std::array<Slot, kSlots> slots_;
    std::array<Slot, kAudioSlots> audio_slots_;
    uint8_t *audio_buffer_ = nullptr;
    live_stream::Clock clock_;
    QueueHandle_t free_slots_ = nullptr;
    QueueHandle_t ready_ = nullptr;
    QueueHandle_t audio_free_ = nullptr;
    QueueHandle_t audio_ready_ = nullptr;
    QueueHandle_t resets_ = nullptr;
    SemaphoreHandle_t rx_stopped_ = nullptr;
    SemaphoreHandle_t pump_stopped_ = nullptr;
    SemaphoreHandle_t audio_stopped_ = nullptr;
    std::atomic<bool> stream_quit_{ true };
    std::atomic<int> listener_fd_{ -1 };
    std::atomic<int> client_fd_{ -1 };
    std::atomic<uint32_t> generation_{ 0 };
    std::atomic<uint32_t> video_dropped_{ 0 };
    std::atomic<uint32_t> audio_dropped_{ 0 };
    std::atomic<uint32_t> width_{ 0 };
    std::atomic<uint32_t> height_{ 0 };
    std::atomic<uint32_t> fps_{ 0 };
    std::atomic<int64_t> last_pts_us_{ 0 };
    int64_t ended_at_us_ = 0;
    std::atomic<StreamState> state_{ StreamState::Offline };
    std::atomic<bool> paused_{ false };
    int64_t pause_started_us_ = 0;
    std::atomic<int64_t> paused_total_us_{ 0 };
    std::atomic<uint32_t> control_sequence_{ 0 };
    bool stream_active_ = false;
    bool rx_started_ = false;
    bool pump_started_ = false;
    bool audio_started_ = false;
    mutable std::mutex stream_lock_;
    std::string stream_error_;

    bool online_ = false;
    bool presenter_started_ = false;
    bool h264_ = false;
    bool sram_acquired_ = false;
    UiMode mode_ = UiMode::Bars;
    bsp_rotation_t rotation_ = BSP_ROTATION_0;
    bool greeting_ = false;
    bool entered_counted_ = false;
    bool pop_scheduled_ = false;
    int64_t greeting_last_playing_us_ = 0;
    int64_t greeting_error_since_us_ = 0;

    lv_display_t *ui_ = nullptr;
    lv_obj_t *top_bar_ = nullptr;
    lv_obj_t *bottom_bar_ = nullptr;
    lv_obj_t *settings_ = nullptr;
    lv_obj_t *title_label_ = nullptr;
    lv_obj_t *message_label_ = nullptr;
    lv_obj_t *codec_icon_ = nullptr;
    lv_obj_t *detail_label_ = nullptr;
    WatchingLoader loader_;
    lv_timer_t *loader_hide_timer_ = nullptr;
    bool loader_waiting_ = false;
    bool loader_completing_ = false;
    bool loader_visible_ = false;
    uint8_t *last_frame_ = nullptr;
    std::atomic<std::size_t> last_frame_len_{ 0 };
    std::atomic<uint32_t> last_frame_generation_{ 0 };
    int64_t last_frame_copy_us_ = 0;
    std::mutex last_frame_lock_;
    lv_timer_t *timer_ = nullptr;
    std::string media_title_;
    bool story_ = false;
    uint32_t loader_accent_ = 0xF59E0B;
    std::string shown_title_;
    std::string shown_message_;
    std::string shown_detail_;
};
