/* SPDX-License-Identifier: MIT */

#include "live_stream_screen.hpp"

#include "audio/audio_output.hpp"
#include "eco_screen.hpp"
#include "greet.hpp"
#include "live/live_stats.hpp"
#include "media/media_cache.hpp"
#include "media_player.hpp"
#include "playback/player.hpp"
#include "screens/media_controls.hpp"
#include "screens/video_player/settings_panel.hpp"
#include "ui_orientation.hpp"
#include "video/mjpeg_renderer.hpp"
#include "video/video_presenter.hpp"
#include "wifi_manager.hpp"
#include "bsp.h"
#include "display_manager.hpp"
#include "resources.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

#include <arpa/inet.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <new>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>

static const char *TAG = "live_stream";

static constexpr uint32_t kReceiveTimeoutUs = 100000;
static constexpr uint32_t kPumpWaitMs = 20;
static constexpr uint32_t kRxStackBytes = 6144;
static constexpr uint32_t kPumpStackBytes = 4096;
static constexpr uint32_t kAudioStackBytes = 4096;
static constexpr UBaseType_t kRxPriority = 4;
static constexpr UBaseType_t kPumpPriority = 3;
static constexpr UBaseType_t kAudioPriority = 5;
static constexpr int64_t kQueueBoundUs = 600000;
static constexpr int64_t kAudioQueueBoundUs = 600000;
static constexpr int64_t kAudioGapWakeUs = 20000;
static constexpr UBaseType_t kAudioPrebufferPackets = 8;
static constexpr int64_t kAudioPrebufferWaitUs = 250000;

static constexpr int32_t kBarHeight = 80;
static constexpr int32_t kPortraitPanelHeight = 640;
static constexpr int32_t kLandscapePanelWidth = 560;
static constexpr uint32_t kRefreshPeriodMs = 250;
static constexpr uint32_t kAutoHideMs = 4000;
static constexpr int32_t kBarPadding = 24;
static constexpr int32_t kIconButton = 72;
static constexpr int32_t kOverlayBufferLines = 32;
static constexpr uint32_t kBarColor = 0x101010;
static constexpr uint32_t kMessageColor = 0xffb74d;
static constexpr const char *kTitle = "Live Stream";

// Greeting mode: Tab5's panel is physically 720x1280 and the main UI is locked
// to BSP_ROTATION_90 landscape (app_entry ui_orientation_start(..., true,
// BSP_ROTATION_90)); BSP_ROTATION_90 is therefore the upright landscape glass
// orientation (is_portrait treats 0/180 as portrait). Zero insets for the whole
// greeting, no 4 s bar window, and timed pop back to the exact prior screen.
static constexpr bsp_rotation_t kGreetingRotation = BSP_ROTATION_90;
static constexpr int64_t kGreetingEndedPopUs = 1500000;
static constexpr int64_t kGreetingErrorPopUs = 1500000;
static constexpr int64_t kGreetingNotPlayingTimeoutUs = 15000000;

struct ControlSend {
    int fd = -1;
    uint8_t bytes[live_stream::kHeaderBytes] = {};
};

static void controlSendTask(void *arg) {
    auto *message = static_cast<ControlSend *>(arg);
    std::size_t sent = 0;
    int stalls = 0;
    while (sent < sizeof(message->bytes)) {
        const ssize_t count = send(message->fd, message->bytes + sent,
                                   sizeof(message->bytes) - sent, MSG_DONTWAIT);
        if (count > 0) {
            sent += static_cast<std::size_t>(count);
            stalls = 0;
            continue;
        }
        if (count < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (++stalls > 40) break;
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }
        break;
    }
    if (sent < sizeof(message->bytes)) ESP_LOGW(TAG, "control send failed");
    delete message;
#ifdef ESP_PLATFORM
    vTaskDeleteWithCaps(nullptr);
#else
    vTaskDelete(nullptr);
#endif
}

/* Clockwise, so a rotation is a shift along the cycle. */
enum class Edge { Top, Right, Bottom, Left };

static LiveStreamScreen *s_active;

// Fed by video_presenter right after draw + present (never on pump submit).
// Touches only live_stats atomics (never `this`), so it is safe from the
// presenter task and harmless if a callback raced teardown. Count only
// lateness beyond a 20 ms on-time window (less than a third of a 15 fps frame
// interval) so draw-cost jitter around the smoothed s_draw_us estimate is not
// mislabelled as a late frame.
static void onPresenterFramePresented(uint64_t pts_us, int64_t late_us, void *) {
    static constexpr int64_t kPresentOnTimeSlackUs = 20000;
    const int64_t counted_late_us = late_us > kPresentOnTimeSlackUs ? late_us : 0;
    live_stats::note_video_presented(pts_us, counted_late_us);
}

static bool is_portrait(bsp_rotation_t rotation) {
    return rotation == BSP_ROTATION_0 || rotation == BSP_ROTATION_180;
}

static Edge panel_edge(Edge edge, bsp_rotation_t rotation) {
    return (Edge)(((int)edge - (int)rotation + 4) % 4);
}

static void add_inset(VideoInsets &insets, Edge edge, int32_t thickness) {
    switch (edge) {
    case Edge::Top:    insets.top = thickness; break;
    case Edge::Right:  insets.right = thickness; break;
    case Edge::Bottom: insets.bottom = thickness; break;
    default:           insets.left = thickness; break;
    }
}

static lv_obj_t *create_bar(lv_obj_t *parent, int32_t width, int32_t height, lv_align_t align) {
    lv_obj_t *bar = lv_container_create(parent, lv_color_hex(kBarColor));
    lv_obj_set_size(bar, width, height);
    lv_obj_align(bar, align, 0, 0);
    lv_obj_set_scrollable(bar, false);
    return bar;
}

LiveStreamScreen::LiveStreamScreen(std::string title, bool story, uint32_t loader_accent,
                                   bool greeting)
    : greeting_(greeting), media_title_(std::move(title)), story_(story),
      loader_accent_(loader_accent) {}

void LiveStreamScreen::build() {
    lv_obj_set_style_bg_color(root_, lv_color_black(), 0);
}

LiveStreamScreen *LiveStreamScreen::activeInstance() {
    return s_active;
}

void LiveStreamScreen::scheduleGreetingPop(const std::string &reason) {
    if (!greeting_ || exited() || pop_scheduled_) return;
    pop_scheduled_ = true;
    greet::notifyGreetingStopping(reason);
    // Defer pop off the current LVGL timer/event stack and hold only a weak_ptr:
    // if an external pop/top()/load() already removed us (exited_ = true) or
    // pushed another screen above us, this lambda must not touch the stack.
    std::weak_ptr<LiveStreamScreen> weak =
        std::static_pointer_cast<LiveStreamScreen>(shared_from_this());
    lv_async_call([weak] {
        auto self = weak.lock();
        if (!self || self->exited()) return;
        if (screen_manager.current_screen() != self.get()) return;
        screen_manager.pop();
    });
}

VideoInsets LiveStreamScreen::insets() const {
    VideoInsets insets;
    if (greeting_) return insets;
    switch (mode_) {
    case UiMode::Bars:
        add_inset(insets, panel_edge(Edge::Top, rotation_), kBarHeight);
        add_inset(insets, panel_edge(Edge::Bottom, rotation_), kBarHeight);
        break;
    case UiMode::Settings:
        if (is_portrait(rotation_)) {
            add_inset(insets, panel_edge(Edge::Bottom, rotation_), kPortraitPanelHeight);
        } else {
            add_inset(insets, panel_edge(Edge::Right, rotation_), kLandscapePanelWidth);
        }
        break;
    default:
        break;
    }
    return insets;
}

bool LiveStreamScreen::openOverlay() {
    DisplayManagerConfig config = {};
    config.present_mode = DisplayPresentMode::Immediate;
    config.render_mode = DisplayRenderMode::Partial;
    config.color_format = LV_COLOR_FORMAT_RGB565;
    config.make_default = false;
    config.viewport.rotation = rotation_;
    config.buffer.lines = kOverlayBufferLines;
    // One draw buffer makes LVGL's flush a blocking PPA blit. With two buffers
    // it queues an async PPA blit while the H.264 video scaler is using PPA,
    // and a full-screen invalidation (hiding the loader) stalls the LVGL task.
    config.buffer.count = 1;
    if (display_manager.create_display(config, &ui_) != ESP_OK) {
        ui_ = nullptr;
        return false;
    }
    buildUi();
    return true;
}

void LiveStreamScreen::resetLoaderState() {
    if (loader_hide_timer_) {
        lv_timer_delete(loader_hide_timer_);
        loader_hide_timer_ = nullptr;
    }
    loader_waiting_ = false;
    loader_completing_ = false;
    loader_visible_ = false;
}

void LiveStreamScreen::setLoaderVisible(bool visible) {
    if (!loader_.root) return;
    if (visible == loader_visible_) return;
    loader_visible_ = visible;
    if (visible) {
        lv_obj_set_hidden(loader_.root, false);
        return;
    }
    lv_obj_set_hidden(loader_.root, true);
    if (!ui_) return;
    // Hiding a full-screen overlay paints the black screen background over
    // framebuffer 0. Flush that wipe before asking the presenter to draw the
    // last still frame again; otherwise a story page (which has no following
    // frame for many seconds) disappears into black.
    lv_refr_now(ui_);
    bsp_display_wait_draw();
    repaintLastFrame();
}

void LiveStreamScreen::repaintLastFrame() {
    if (!stream_active_ || !last_frame_ || !free_slots_) return;
    int slot = -1;
    if (xQueueReceive(free_slots_, &slot, pdMS_TO_TICKS(20)) != pdTRUE) return;
    std::size_t len = 0;
    {
        std::lock_guard<std::mutex> guard(last_frame_lock_);
        if (last_frame_generation_.load() == generation_.load()) {
            len = last_frame_len_.load();
            if (len > 0 && len <= kSlotBytes) {
                std::memcpy(slots_[slot].data, last_frame_, len);
            } else {
                len = 0;
            }
        }
    }
    if (len == 0) {
        slots_[slot].state.store(SlotState::Pump);
        releaseSlot(slot);
        return;
    }
    slots_[slot].state.store(SlotState::Pump);
    if (!video_presenter_submit(slots_[slot].data, len, releaseFrame, &slots_[slot], true, 0)) {
        releaseSlot(slot);
    }
}

void LiveStreamScreen::closeOverlay() {
    if (!ui_) return;
    resetLoaderState();
    watching_loader_destroy(loader_);
    eco_screen::detach(ui_);
    display_manager.delete_display(ui_);
    ui_ = nullptr;
    top_bar_ = nullptr;
    bottom_bar_ = nullptr;
    settings_ = nullptr;
    title_label_ = nullptr;
    message_label_ = nullptr;
    codec_icon_ = nullptr;
    detail_label_ = nullptr;
}

void LiveStreamScreen::buildUi() {
    lv_obj_t *screen = lv_display_get_screen_active(ui_);
    resetLoaderState();
    watching_loader_destroy(loader_);
    lv_obj_clean(screen);
    lv_obj_set_style_bg_color(screen, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(screen, lv_color_white(), 0);
    lv_obj_set_style_pad_all(screen, 0, 0);
    lv_obj_set_scrollable(screen, false);
    shown_title_.clear();
    shown_message_.clear();
    shown_detail_.clear();

    /* Styleless, so a press changes nothing and never invalidates the video. */
    lv_obj_t *video = lv_container_create(screen);
    lv_obj_set_size(video, lv_pct(100), lv_pct(100));
    lv_obj_set_scrollable(video, false);
    lv_obj_add_event_fn(video, LV_EVENT_CLICKED, [this](lv_event_t *) {
        if (greeting_) {
            // Greeting touch interrupt: same local exit path as /greet/stop
            // (stop stream, release SRAM/presenter, pop to exact prior screen).
            scheduleGreetingPop("touch");
            return;
        }
        if (state_.load() == StreamState::Playing) {
            setPaused(!paused_.load());
            return;
        }
        requestMode(mode_ == UiMode::Hidden ? UiMode::Bars : UiMode::Hidden);
    });

    loader_ = watching_loader_create(screen, 0x000000, 0xFFFFFF, 0x9A9A9A);
    watching_loader_set_accent(loader_, loader_accent_);
    // The Tab5 waits with the aperture on screen and the caption right under
    // it: the brand line is the watching.im host's, and a reader waiting on a
    // slow link wants to know what the wait is.
    if (loader_.brand) lv_obj_set_hidden(loader_.brand, true);
    watching_loader_set_caption(loader_, "Streaming...");
    loader_visible_ = true;

    message_label_ = lv_label_create(screen);
    lv_label_set_text(message_label_, "");
    lv_obj_set_width(message_label_, lv_pct(80));
    lv_obj_set_style_text_align(message_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(message_label_, lv_color_hex(0x9A9A9A), 0);
    lv_obj_set_style_bg_opa(message_label_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(message_label_, 0, 0);
    lv_obj_set_style_pad_all(message_label_, 0, 0);
    // The message is a note about what went wrong, not a title card in the
    // middle of the picture: it sits at the bottom of the video, centred
    // and grey, just above the bar that carries the stream's own detail.
    lv_obj_align(message_label_, LV_ALIGN_BOTTOM_MID, 0, -(kBarHeight + 16));

    top_bar_ = create_bar(screen, lv_pct(100), kBarHeight, LV_ALIGN_TOP_MID);
    buildTopBar(top_bar_);
    bottom_bar_ = create_bar(screen, lv_pct(100), kBarHeight, LV_ALIGN_BOTTOM_MID);
    buildBottomBar(bottom_bar_);

    settings_ = buildPanel(screen);
    player_settings_panel_build(settings_, [this] { requestMode(UiMode::Bars); });

    lv_obj_set_hidden(top_bar_, mode_ != UiMode::Bars);
    lv_obj_set_hidden(bottom_bar_, mode_ != UiMode::Bars);
    lv_obj_set_hidden(settings_, mode_ != UiMode::Settings);

    /* Settle the bars while their initial invalidations can still be dropped. */
    lv_obj_update_layout(screen);
    eco_screen::attach(ui_);
}

void LiveStreamScreen::buildTopBar(lv_obj_t *parent) {
    const char *title = media_title_.empty() ? kTitle : media_title_.c_str();
    title_label_ = media_top_bar_build(parent, title, [this] { this->back(); }, nullptr).title;
    media_top_bar_fit_title(parent, title_label_);
}

lv_obj_t *LiveStreamScreen::buildPanel(lv_obj_t *screen) {
    return is_portrait(rotation_)
        ? create_bar(screen, lv_pct(100), kPortraitPanelHeight, LV_ALIGN_BOTTOM_MID)
        : create_bar(screen, kLandscapePanelWidth, lv_pct(100), LV_ALIGN_RIGHT_MID);
}

void LiveStreamScreen::buildBottomBar(lv_obj_t *parent) {
    lv_obj_set_style_pad_hor(parent, kBarPadding, 0);
    /* The codec mark sits on the same left edge as the top bar's chevron
     * (24 px in: the top bar reaches it with 8 bar pad + 8 button pad + 8
     * label pad, the bottom bar with its 24 px bar pad). The debug text is
     * centred on the bar in grey, over the full width, so the mark and the
     * settings button bracket it. */
    codec_icon_ = lv_label_create(parent);
    lv_obj_set_style_text_font(codec_icon_, &icon_36, 0);
    lv_obj_set_style_text_color(codec_icon_, lv_color_white(), 0);
    lv_label_set_text(codec_icon_, TABLER_PHOTO);
    lv_obj_align(codec_icon_, LV_ALIGN_LEFT_MID, 0, 0);

    detail_label_ = lv_label_create(parent);
    lv_obj_set_width(detail_label_, LV_PCT(100));
    lv_obj_set_style_text_align(detail_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(detail_label_, lv_color_hex(0x9A9A9A), 0);
    lv_label_set_long_mode(detail_label_, LV_LABEL_LONG_DOT);
    lv_obj_align(detail_label_, LV_ALIGN_CENTER, 0, 0);

    lv_obj_t *settings = media_icon_button(parent, kIconButton, &icon_36,
                                           TABLER_ADJUSTMENTS_HORIZONTAL, lv_color_white());
    lv_obj_align(settings, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_add_event_fn(settings, LV_EVENT_CLICKED, [this](lv_event_t *) {
        requestMode(UiMode::Settings);
    });
}

void LiveStreamScreen::setMode(UiMode mode) {
    if (greeting_ && mode != UiMode::Hidden) return;
    if (!ui_ || mode == mode_) return;
    mode_ = mode;
    if (greeting_) greet::setGreetingUiMode(static_cast<int>(mode));

    if (mode != UiMode::Bars) {
        lv_obj_set_hidden(top_bar_, true);
        lv_obj_set_hidden(bottom_bar_, true);
    }
    if (mode != UiMode::Settings) lv_obj_set_hidden(settings_, true);
    lv_refr_now(ui_);
    bsp_display_wait_draw();
    video_presenter_set_ui_insets(insets());
    // MJPEG frames are not retained by the presenter; redraw a story page
    // (or the latest video frame) into the newly resized clip rectangle.
    repaintLastFrame();

    if (mode == UiMode::Bars) {
        lv_obj_set_hidden(top_bar_, false);
        lv_obj_set_hidden(bottom_bar_, false);
    } else if (mode == UiMode::Settings) {
        lv_obj_send_event(settings_, LV_EVENT_REFRESH, nullptr);
        lv_obj_set_hidden(settings_, false);
    }
    if (mode == UiMode::Hidden) return;
    lv_display_trigger_activity(ui_);
    refresh();
}

void LiveStreamScreen::requestMode(UiMode mode) {
    if (greeting_) return;
    lv_async_call([this, mode] {
        if (s_active == this) setMode(mode);
    });
}

void LiveStreamScreen::sendControl(bool pause) {
    const int fd = client_fd_.load();
    if (fd < 0) return;
    auto *message = new (std::nothrow) ControlSend();
    if (!message) return;
    message->fd = fd;
    live_stream::PacketHeader header;
    header.kind = pause ? live_stream::PacketKind::StreamPause
                        : live_stream::PacketKind::StreamResume;
    header.sequence = control_sequence_.fetch_add(1);
    if (!live_stream::encode_header(header, message->bytes)) {
        delete message;
        return;
    }
#ifdef ESP_PLATFORM
    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        controlSendTask, "live_ctl", 3072, message, 3, nullptr, tskNO_AFFINITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t created =
        xTaskCreate(controlSendTask, "live_ctl", 3072, message, 3, nullptr);
#endif
    if (created != pdPASS) {
        delete message;
        ESP_LOGW(TAG, "control task failed to start");
    }
}

void LiveStreamScreen::setPaused(bool paused) {
    if (greeting_) return;
    if (paused_.load() == paused) return;
    if (paused) {
        pause_started_us_ = esp_timer_get_time();
        paused_.store(true);
        requestMode(UiMode::Bars);
        ESP_LOGI(TAG, "paused playback");
        sendControl(true);
    } else {
        const int64_t now = esp_timer_get_time();
        const int64_t paused_us = pause_started_us_ > 0 ? now - pause_started_us_ : 0;
        if (paused_us > 0) paused_total_us_.fetch_add(paused_us);
        pause_started_us_ = 0;
        paused_.store(false);
        ESP_LOGI(TAG, "resumed playback after %lld ms", (long long)(paused_us / 1000));
        sendControl(false);
    }
    refresh();
}

void LiveStreamScreen::rotate(bsp_rotation_t rotation) {
    if (greeting_) rotation = kGreetingRotation;
    if (rotation == rotation_) return;
    rotation_ = rotation;
    video_presenter_set_rotation(rotation);
    if (!ui_) return;

    lv_refr_now(ui_);
    lv_display_enable_invalidation(ui_, false);
    display_manager.set_rotation(ui_, rotation);
    buildUi();
    lv_display_enable_invalidation(ui_, true);
    video_presenter_set_ui_insets(insets());
    if (mode_ == UiMode::Bars) {
        lv_obj_invalidate(top_bar_);
        lv_obj_invalidate(bottom_bar_);
    } else if (mode_ == UiMode::Settings) {
        lv_obj_invalidate(settings_);
    }
    refresh();
}

void LiveStreamScreen::onEnter() {
    s_active = this;
    if (!entered_counted_) {
        entered_counted_ = true;
        greet::liveScreenEntered();
    }
    media_cache_stop();
    wifi::manager().set_power_save(wifi::PowerSave::None);
    rotation_ = greeting_ ? kGreetingRotation : ui_orientation_current();
    mode_ = greeting_ ? UiMode::Hidden : UiMode::Bars;
    pop_scheduled_ = false;
    greeting_error_since_us_ = 0;
    greeting_last_playing_us_ = esp_timer_get_time();
    if (greeting_) {
        greet::setGreetingUiMode(static_cast<int>(mode_));
        greet::notifyGreetingEnter();
    }
    online_ = false;
    paused_.store(false);
    pause_started_us_ = 0;
    paused_total_us_.store(0);
    control_sequence_.store(0);
    ended_at_us_ = 0;
    last_pts_us_.store(0);
    state_.store(StreamState::Offline);
    {
        std::lock_guard<std::mutex> guard(stream_lock_);
        stream_error_.clear();
    }
    if (!openOverlay()) {
        if (greeting_) scheduleGreetingPop("start_overlay_failed");
        else showStartError({});
        return;
    }
    eco_screen::playback_begin(!story_);

    const SharedSram sram = media_player_acquire_sram();
    sram_acquired_ = true;
    if (!video_presenter_begin(sram, rotation_)) {
        closeOverlay();
        media_player_release_sram();
        sram_acquired_ = false;
        if (greeting_) scheduleGreetingPop("start_presenter_failed");
        else showStartError(video_presenter_error());
        return;
    }
    presenter_started_ = true;

    h264_ = false;
    std::string error;
    if (!openStreamForCodec(false)) {
        video_presenter_end();
        presenter_started_ = false;
        closeOverlay();
        media_player_release_sram();
        sram_acquired_ = false;
        if (greeting_) scheduleGreetingPop("start_decoder_failed");
        else showStartError(video_presenter_error());
        return;
    }
    player_close();
    video_presenter_set_present_cb(onPresenterFramePresented, nullptr);
    video_presenter_set_ui_insets(insets());
    ui_orientation_set_listener([](bsp_rotation_t rotation, void *arg) {
        static_cast<LiveStreamScreen *>(arg)->rotate(rotation);
    }, this);

    /* The first LVGL pass covers the whole screen, video area included. */
    lv_refr_now(ui_);
    bsp_display_wait_draw();

    timer_ = lv_timer_create([](lv_timer_t *timer) {
        static_cast<LiveStreamScreen *>(lv_timer_get_user_data(timer))->tick();
    }, kRefreshPeriodMs, this);
    refresh();
}

void LiveStreamScreen::onExit() {
    if (s_active == this) s_active = nullptr;
    video_presenter_set_present_cb(nullptr, nullptr);
    if (timer_) {
        lv_timer_delete(timer_);
        timer_ = nullptr;
    }
    eco_screen::playback_end();
    stopStream();
    closeOverlay();
    if (presenter_started_) {
        video_presenter_end();
        presenter_started_ = false;
    }
    ui_orientation_set_listener(nullptr, nullptr);
    if (sram_acquired_) {
        media_player_release_sram();
        sram_acquired_ = false;
    }
    online_ = false;
    ended_at_us_ = 0;
    last_pts_us_.store(0);
    state_.store(StreamState::Offline);
    wifi::manager().set_power_save(wifi::PowerSave::Default);
    media_cache_start();
    if (greeting_) {
        greet::setGreetingUiMode(0);
        greet::notifyGreetingExit();
    }
    if (entered_counted_) {
        entered_counted_ = false;
        greet::liveScreenExited();
    }
}

LiveStreamScreen::~LiveStreamScreen() {
    if (timer_) lv_timer_delete(timer_);
    stopStream();
    closeOverlay();
}

void LiveStreamScreen::showStartError(const std::string &message) {
    auto modal = lv_modal_open(root_);
    lv_modal_title_create(modal, kTitle);
    lv_modal_message_create(modal, message.empty() ? "video output unavailable" : message.c_str());
    lv_modal_button_create(modal, "Close", LV_MODAL_BUTTON_TYPE_PRIMARY, [this, modal](lv_event_t *) {
        lv_modal_close(modal);
        back();
    });
}

bool LiveStreamScreen::openStreamForCodec(bool h264) {
    h264_ = h264;
    if (codec_icon_) {
        /* Photo for JPEG frames, film for the interframe stream. */
        lv_label_set_text(codec_icon_, h264 ? TABLER_MOVIE : TABLER_PHOTO);
    }
    TrackInfo track;
    if (h264) {
        /* The host sends H.264 access units as length-prefixed (AVCC) NALs,
         * the same layout the local file playback feeds the decoder, with the
         * SPS/PPS in front of each unit so no codec-private block is needed. */
        track.codec = CodecId::H264;
        track.nal_length_size = 4;
    } else {
        track.codec = CodecId::Mjpeg;
    }
    std::string error;
    const bool ok = video_presenter_open_stream(track, &error, !h264);
    if (!ok) setError(error.empty() ? "video decoder unavailable" : error);
    return ok;
}

int LiveStreamScreen::openListener(std::string *error) {
    const int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        *error = std::string("cannot create TCP listener: ") + std::strerror(errno);
        return -1;
    }
    const int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons(live_stream::kPort);
    if (bind(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) != 0 ||
        listen(fd, 1) != 0) {
        const int saved = errno;
        close(fd);
        *error = std::string("cannot listen on TCP port 5088: ") + std::strerror(saved);
        return -1;
    }
    listener_fd_.store(fd);
    return fd;
}

bool LiveStreamScreen::startStream(std::string *error) {
    if (stream_active_) return true;
    stream_active_ = true;
    live_stats::reset_session();
    stream_quit_.store(false);
    rx_started_ = false;
    pump_started_ = false;
    audio_started_ = false;
    video_dropped_.store(0);
    audio_dropped_.store(0);
    width_.store(0);
    height_.store(0);
    fps_.store(0);
    last_pts_us_.store(0);
    last_frame_len_.store(0);
    last_frame_generation_.store(0);
    last_frame_copy_us_ = 0;
    ended_at_us_ = 0;
    clock_.reset();
    {
        std::lock_guard<std::mutex> guard(stream_lock_);
        stream_error_.clear();
    }

    const medf_arena_t arena = player_arena();
    if (!arena.data || arena.size < kSlots * kSlotBytes) {
        *error = "no memory for live video frames";
    } else {
        last_frame_ = static_cast<uint8_t *>(
            heap_caps_malloc(kSlotBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        audio_buffer_ = static_cast<uint8_t *>(
            heap_caps_malloc(kAudioSlots * kAudioSlotBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!last_frame_ || !audio_buffer_) {
            *error = last_frame_ ? "no memory for live audio frames"
                                 : "no memory for live still frame";
        } else {
            for (std::size_t i = 0; i < kSlots; i++) {
                slots_[i].owner = this;
                slots_[i].data = arena.data + i * kSlotBytes;
                slots_[i].index = static_cast<int>(i);
                slots_[i].state.store(SlotState::Free);
            }
            for (std::size_t i = 0; i < kAudioSlots; i++) {
                audio_slots_[i].owner = this;
                audio_slots_[i].data = audio_buffer_ + i * kAudioSlotBytes;
                audio_slots_[i].index = static_cast<int>(i);
                audio_slots_[i].state.store(SlotState::Free);
            }
            free_slots_ = xQueueCreate(kSlots, sizeof(int));
            ready_ = xQueueCreate(kSlots, sizeof(VideoPacket));
            audio_free_ = xQueueCreate(kAudioSlots, sizeof(int));
            audio_ready_ = xQueueCreate(kAudioSlots, sizeof(AudioPacket));
            resets_ = xQueueCreate(kSlots, sizeof(Reset));
            rx_stopped_ = xSemaphoreCreateBinary();
            pump_stopped_ = xSemaphoreCreateBinary();
            audio_stopped_ = xSemaphoreCreateBinary();
            if (!free_slots_ || !ready_ || !audio_free_ || !audio_ready_ || !resets_ ||
                !rx_stopped_ || !pump_stopped_ || !audio_stopped_) {
                *error = "no memory for live stream tasks";
            } else {
                for (std::size_t i = 0; i < kSlots; i++) {
                    const int slot = static_cast<int>(i);
                    xQueueSend(free_slots_, &slot, 0);
                }
                for (std::size_t i = 0; i < kAudioSlots; i++) {
                    const int slot = static_cast<int>(i);
                    xQueueSend(audio_free_, &slot, 0);
                }
                if (openListener(error) < 0) {
                    /* stopStream() below releases the partial setup. */
                } else {
#ifdef ESP_PLATFORM
                    const BaseType_t rx = xTaskCreatePinnedToCoreWithCaps(
                        rxMain, "live_rx", kRxStackBytes, this, kRxPriority, nullptr, tskNO_AFFINITY,
                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
                    const BaseType_t rx =
                        xTaskCreate(rxMain, "live_rx", kRxStackBytes, this, kRxPriority, nullptr);
#endif
                    rx_started_ = rx == pdPASS;
#ifdef ESP_PLATFORM
                    const BaseType_t pump = xTaskCreatePinnedToCoreWithCaps(
                        pumpMain, "live_pump", kPumpStackBytes, this, kPumpPriority, nullptr,
                        tskNO_AFFINITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
                    const BaseType_t pump =
                        xTaskCreate(pumpMain, "live_pump", kPumpStackBytes, this, kPumpPriority, nullptr);
#endif
                    pump_started_ = pump == pdPASS;
#ifdef ESP_PLATFORM
                    // Keep audio on the UI core (LVGL runs at priority 4 there);
                    // the video presenter/decoder own core 0 at higher priority.
                    const BaseType_t audio = xTaskCreatePinnedToCoreWithCaps(
                        audioMain, "live_audio", kAudioStackBytes, this, kAudioPriority, nullptr,
                        1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
                    const BaseType_t audio = xTaskCreate(
                        audioMain, "live_audio", kAudioStackBytes, this, kAudioPriority, nullptr);
#endif
                    audio_started_ = audio == pdPASS;
                    if (rx_started_ && pump_started_ && audio_started_) {
                        greet::setStreamListening(true);
                        state_.store(StreamState::Listening);
                        ESP_LOGI(TAG, "listening on TCP port %u", live_stream::kPort);
                        return true;
                    }
                    *error = "no memory for live stream tasks";
                }
            }
        }
    }

    const std::string failure = *error;
    stopStream();
    setError(failure);
    return false;
}

void LiveStreamScreen::stopStream() {
    greet::setStreamListening(false);
    if (!stream_active_) return;
    live_stats::end_session();
    stream_quit_.store(true);
    paused_.store(false);
    pause_started_us_ = 0;
    paused_total_us_.store(0);
    generation_.fetch_add(1);

    const int listener = listener_fd_.exchange(-1);
    if (listener >= 0) {
        shutdown(listener, SHUT_RDWR);
        close(listener);
    }
    closeClient();

    if (rx_started_) xSemaphoreTake(rx_stopped_, portMAX_DELAY);
    if (pump_started_) xSemaphoreTake(pump_stopped_, portMAX_DELAY);
    if (audio_started_) xSemaphoreTake(audio_stopped_, portMAX_DELAY);
    rx_started_ = false;
    pump_started_ = false;
    audio_started_ = false;

    VideoPacket packet;
    while (ready_ && xQueueReceive(ready_, &packet, 0) == pdTRUE) releaseSlot(packet.slot);
    AudioPacket audio_packet;
    while (audio_ready_ && xQueueReceive(audio_ready_, &audio_packet, 0) == pdTRUE) {
        releaseAudioSlot(audio_packet.slot);
    }
    video_presenter_flush();

    if (free_slots_) {
        int slot = -1;
        int returned = 0;
        while (xQueueReceive(free_slots_, &slot, 0) == pdTRUE) returned++;
        if (returned != static_cast<int>(kSlots)) {
            ESP_LOGE(TAG, "slot ownership leak: %d/%u free", returned, (unsigned)kSlots);
        }
    }
    if (audio_free_) {
        int slot = -1;
        int returned = 0;
        while (xQueueReceive(audio_free_, &slot, 0) == pdTRUE) returned++;
        if (returned != static_cast<int>(kAudioSlots)) {
            ESP_LOGE(TAG, "audio slot ownership leak: %d/%u free", returned,
                     (unsigned)kAudioSlots);
        }
    }
    for (Slot &slot : slots_) {
        if (slot.state.load() != SlotState::Free) {
            ESP_LOGE(TAG, "slot %d still held at shutdown", slot.index);
        }
        slot.data = nullptr;
    }
    for (Slot &slot : audio_slots_) {
        if (slot.state.load() != SlotState::Free) {
            ESP_LOGE(TAG, "audio slot %d still held at shutdown", slot.index);
        }
        slot.data = nullptr;
    }

    if (free_slots_) vQueueDelete(free_slots_);
    if (ready_) vQueueDelete(ready_);
    if (audio_free_) vQueueDelete(audio_free_);
    if (audio_ready_) vQueueDelete(audio_ready_);
    if (resets_) vQueueDelete(resets_);
    if (rx_stopped_) vSemaphoreDelete(rx_stopped_);
    if (pump_stopped_) vSemaphoreDelete(pump_stopped_);
    if (audio_stopped_) vSemaphoreDelete(audio_stopped_);
    free_slots_ = nullptr;
    ready_ = nullptr;
    audio_free_ = nullptr;
    audio_ready_ = nullptr;
    resets_ = nullptr;
    rx_stopped_ = nullptr;
    pump_stopped_ = nullptr;
    audio_stopped_ = nullptr;
    if (audio_buffer_) {
        heap_caps_free(audio_buffer_);
        audio_buffer_ = nullptr;
    }
    if (last_frame_) {
        heap_caps_free(last_frame_);
        last_frame_ = nullptr;
    }
    last_frame_len_.store(0);
    last_frame_generation_.store(0);
    stream_active_ = false;
    state_.store(StreamState::Offline);
}

void LiveStreamScreen::closeClient() {
    const int fd = client_fd_.exchange(-1);
    if (fd < 0) return;
    shutdown(fd, SHUT_RDWR);
    close(fd);
}

void LiveStreamScreen::rxMain(void *arg) {
    auto *self = static_cast<LiveStreamScreen *>(arg);
    self->rxLoop();
    xSemaphoreGive(self->rx_stopped_);
#ifdef ESP_PLATFORM
    vTaskDeleteWithCaps(nullptr);
#else
    vTaskDelete(nullptr);
#endif
}

void LiveStreamScreen::pumpMain(void *arg) {
    auto *self = static_cast<LiveStreamScreen *>(arg);
    self->pumpLoop();
    xSemaphoreGive(self->pump_stopped_);
#ifdef ESP_PLATFORM
    vTaskDeleteWithCaps(nullptr);
#else
    vTaskDelete(nullptr);
#endif
}

void LiveStreamScreen::audioMain(void *arg) {
    auto *self = static_cast<LiveStreamScreen *>(arg);
    self->audioLoop();
    xSemaphoreGive(self->audio_stopped_);
#ifdef ESP_PLATFORM
    vTaskDeleteWithCaps(nullptr);
#else
    vTaskDelete(nullptr);
#endif
}

void LiveStreamScreen::beginGeneration(StreamState state) {
    clock_.reset();
    paused_total_us_.store(0);
    width_.store(0);
    height_.store(0);
    fps_.store(0);
    if (state == StreamState::Connecting) {
        last_frame_len_.store(0);
        last_frame_generation_.store(0);
        last_frame_copy_us_ = 0;
    }
    if (state != StreamState::Ended) last_pts_us_.store(0);
    const uint32_t generation = generation_.fetch_add(1) + 1;
    state_.store(state);
    Reset reset = { generation };
    if (xQueueSend(resets_, &reset, 0) != pdTRUE) {
        Reset ignored;
        xQueueReceive(resets_, &ignored, 0);
        xQueueSend(resets_, &reset, 0);
    }
}

void LiveStreamScreen::rxLoop() {
    while (!stream_quit_.load()) {
        const int listener = listener_fd_.load();
        if (listener < 0) break;
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(listener, &readable);
        timeval timeout = { 0, static_cast<suseconds_t>(kReceiveTimeoutUs) };
        const int selected = select(listener + 1, &readable, nullptr, nullptr, &timeout);
        if (selected == 0) continue;
        if (selected < 0) {
            if (stream_quit_.load() || errno == EINTR) continue;
            setError(std::string("TCP listener failed: ") + std::strerror(errno));
            break;
        }

        const int fd = accept(listener, nullptr, nullptr);
        if (fd < 0) {
            if (stream_quit_.load() || errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
                continue;
            }
            setError(std::string("TCP accept failed: ") + std::strerror(errno));
            continue;
        }
        if (stream_quit_.load()) {
            close(fd);
            break;
        }
        client_fd_.store(fd);
        {
            std::lock_guard<std::mutex> guard(stream_lock_);
            stream_error_.clear();
        }
        beginGeneration(StreamState::Connecting);
        const bool failed = serveClient(fd);
        closeClient();
        if (!stream_quit_.load()) {
            const StreamState prior = state_.load();
            if (!failed && prior == StreamState::Playing) {
                ended_at_us_ = esp_timer_get_time();
                beginGeneration(StreamState::Ended);
            } else {
                beginGeneration(prior == StreamState::Error || failed ? StreamState::Error
                                                                      : StreamState::Listening);
            }
        }
    }
}

bool LiveStreamScreen::readExact(int fd, void *data, std::size_t bytes) {
    auto *out = static_cast<uint8_t *>(data);
    std::size_t got = 0;
    while (got < bytes && !stream_quit_.load()) {
        const ssize_t count = recv(fd, out + got, bytes - got, 0);
        if (count > 0) {
            got += static_cast<std::size_t>(count);
            continue;
        }
        if (count == 0) return false;
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
        return false;
    }
    return got == bytes;
}

bool LiveStreamScreen::discardPayload(uint32_t bytes) {
    uint8_t discarded[2048];
    while (bytes) {
        const std::size_t chunk = bytes < sizeof(discarded) ? bytes : sizeof(discarded);
        if (!readExact(client_fd_.load(), discarded, chunk)) return false;
        bytes -= static_cast<uint32_t>(chunk);
    }
    return true;
}

bool LiveStreamScreen::readPayloadText(int fd, uint32_t bytes, std::string *out) {
    out->clear();
    char buffer[512];
    while (bytes) {
        const std::size_t chunk = bytes < sizeof(buffer) ? bytes : sizeof(buffer);
        if (!readExact(fd, buffer, chunk)) return false;
        if (out->size() < 1024) {
            const std::size_t room = 1024 - out->size();
            out->append(buffer, chunk < room ? chunk : room);
        }
        bytes -= static_cast<uint32_t>(chunk);
    }
    return true;
}

bool LiveStreamScreen::serveClient(int fd) {
    timeval timeout = { 0, static_cast<suseconds_t>(kReceiveTimeoutUs) };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    const int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

    while (!stream_quit_.load()) {
        uint8_t bytes[live_stream::kHeaderBytes];
        if (!readExact(fd, bytes, sizeof(bytes))) {
            /* A pause keeps the host deliberately quiet (both workers wait on
             * the playback clock), so a read timeout while paused is the
             * stream being paused, not a dead peer. The host stays silent for
             * the whole pause; resume traffic ends the quiet line. A peer that
             * dies mid-pause is caught when the resume send fails. */
            if (paused_.load() && !stream_quit_.load()) continue;
            return false;
        }
        live_stream::PacketHeader header;
        if (!live_stream::parse_header(bytes, &header)) {
            setError("Invalid T5M1 packet header");
            return true;
        }
        if (header.payload_bytes > live_stream::kMaxPayloadBytes) {
            setError("Packet exceeds the 4 MiB payload limit");
            return true;
        }

        switch (header.kind) {
        case live_stream::PacketKind::SessionStart: {
            if (!discardPayload(header.payload_bytes)) return false;
            {
                std::lock_guard<std::mutex> guard(stream_lock_);
                stream_error_.clear();
            }
            const bool h264 = (header.flags & live_stream::kSessionFlagH264) != 0;
            if (presenter_started_ && h264 != h264_ && !openStreamForCodec(h264)) {
                return true;
            }
            beginGeneration(StreamState::Connecting);
            break;
        }
        case live_stream::PacketKind::VideoMjpeg:
            if (!receiveVideo(header)) return false;
            break;
        case live_stream::PacketKind::SessionEnd:
            if (!discardPayload(header.payload_bytes)) return false;
            return false;
        case live_stream::PacketKind::SessionError: {
            std::string detail;
            if (!readPayloadText(fd, header.payload_bytes, &detail)) return false;
            setError(detail.empty() ? "Sender reported a session error" : detail);
            return true;
        }
        case live_stream::PacketKind::AudioPcmS16le:
            if (!receiveAudio(header)) return false;
            break;
        default:
            /* Unknown kinds are skippable so the protocol can grow. */
            if (!discardPayload(header.payload_bytes)) return false;
            break;
        }
    }
    return false;
}

void LiveStreamScreen::dropOldest() {
    VideoPacket oldest;
    if (xQueueReceive(ready_, &oldest, 0) != pdTRUE) return;
    releaseSlot(oldest.slot);
    video_dropped_.fetch_add(1);
    live_stats::note_video_dropped();
}

bool LiveStreamScreen::acquireSlot(int64_t due_us, int *slot) {
    VideoPacket oldest;
    while (xQueuePeek(ready_, &oldest, 0) == pdTRUE) {
        const bool stale = oldest.generation != generation_.load();
        const bool beyond_bound = !stale && due_us > oldest.due_us &&
                                  due_us - oldest.due_us > kQueueBoundUs;
        if (!stale && !beyond_bound) break;
        dropOldest();
    }

    if (xQueueReceive(free_slots_, slot, 0) != pdTRUE) {
        /* Only packets still in our queue are unheld. Presenter-owned slots
         * cannot be revoked; their incoming replacement is discarded instead. */
        dropOldest();
        if (xQueueReceive(free_slots_, slot, 0) != pdTRUE) return false;
    }
    const SlotState previous = slots_[*slot].state.exchange(SlotState::Receiving);
    if (previous != SlotState::Free) {
        ESP_LOGE(TAG, "slot %d acquired in state %u", *slot, (unsigned)previous);
    }
    return true;
}

bool LiveStreamScreen::receiveVideo(const live_stream::PacketHeader &header) {
    const int64_t due_us = clock_.due_us(header.pts_us, esp_timer_get_time());
    const bool fits = h264_
        ? header.payload_bytes <= kSlotBytes
        : header.width && header.height && MjpegRenderer::fits(header.width, header.height);
    if (header.payload_bytes > kSlotBytes || !fits) {
        if (!discardPayload(header.payload_bytes)) return false;
        video_dropped_.fetch_add(1);
        live_stats::note_video_dropped();
        setError(header.payload_bytes > kSlotBytes ? "video frame exceeds the 512 KiB slot size"
                                                   : "Unsupported video dimensions");
        return true;
    }

    int slot = -1;
    if (!acquireSlot(due_us, &slot)) {
        if (!discardPayload(header.payload_bytes)) return false;
        video_dropped_.fetch_add(1);
        live_stats::note_video_dropped();
        return true;
    }
    if (!readExact(client_fd_.load(), slots_[slot].data, header.payload_bytes)) {
        releaseSlot(slot);
        return false;
    }
    if (last_frame_) {
        const int64_t now_us = esp_timer_get_time();
        if (last_frame_len_.load() == 0 || now_us - last_frame_copy_us_ >= 250000) {
            std::lock_guard<std::mutex> guard(last_frame_lock_);
            std::memcpy(last_frame_, slots_[slot].data, header.payload_bytes);
            last_frame_len_.store(header.payload_bytes);
            last_frame_generation_.store(generation_.load());
            last_frame_copy_us_ = now_us;
        }
    }

    VideoPacket packet = { slot, header.payload_bytes, due_us, generation_.load(),
                           header.pts_us };
    slots_[slot].state.store(SlotState::Queued);
    if (xQueueSend(ready_, &packet, 0) != pdTRUE) {
        releaseSlot(slot);
        video_dropped_.fetch_add(1);
        live_stats::note_video_dropped();
        return true;
    }
    width_.store(header.width);
    height_.store(header.height);
    fps_.store(header.format);
    live_stats::note_geometry(header.width, header.height, header.format);
    if (header.pts_us > last_pts_us_.load()) last_pts_us_.store(header.pts_us);
    {
        std::lock_guard<std::mutex> guard(stream_lock_);
        stream_error_.clear();
    }
    state_.store(StreamState::Playing);
    return true;
}

bool LiveStreamScreen::acquireAudioSlot(int64_t due_us, int *slot) {
    AudioPacket oldest;
    while (xQueuePeek(audio_ready_, &oldest, 0) == pdTRUE) {
        const bool stale = oldest.generation != generation_.load();
        const bool beyond_bound = !stale && due_us > oldest.due_us &&
                                  due_us - oldest.due_us > kAudioQueueBoundUs;
        if (!stale && !beyond_bound) break;
        dropOldestAudio();
    }

    if (xQueueReceive(audio_free_, slot, 0) != pdTRUE) {
        dropOldestAudio();
        if (xQueueReceive(audio_free_, slot, 0) != pdTRUE) return false;
    }
    const SlotState previous = audio_slots_[*slot].state.exchange(SlotState::Receiving);
    if (previous != SlotState::Free) {
        ESP_LOGE(TAG, "audio slot %d acquired in state %u", *slot, (unsigned)previous);
    }
    return true;
}

bool LiveStreamScreen::receiveAudio(const live_stream::PacketHeader &header) {
    const bool geometry_ok =
        header.width == live_stream::kPcmSampleRate &&
        header.height == live_stream::kPcmChannels &&
        header.format == live_stream::kPcmBits;
    const std::size_t frame_bytes = live_stream::kPcmChannels * (live_stream::kPcmBits / 8);
    if (!geometry_ok || !header.payload_bytes ||
        header.payload_bytes > kAudioSlotBytes || (header.payload_bytes % frame_bytes) != 0) {
        if (!discardPayload(header.payload_bytes)) return false;
        audio_dropped_.fetch_add(1);
        live_stats::note_audio_dropped();
        return true;
    }

    const int64_t due_us = clock_.due_us(header.pts_us, esp_timer_get_time());
    int slot = -1;
    if (!acquireAudioSlot(due_us, &slot)) {
        if (!discardPayload(header.payload_bytes)) return false;
        audio_dropped_.fetch_add(1);
        live_stats::note_audio_dropped();
        return true;
    }
    if (!readExact(client_fd_.load(), audio_slots_[slot].data, header.payload_bytes)) {
        releaseAudioSlot(slot);
        return false;
    }

    AudioPacket packet = { slot, header.payload_bytes, due_us, generation_.load(),
                           header.pts_us };
    audio_slots_[slot].state.store(SlotState::Queued);
    if (xQueueSend(audio_ready_, &packet, 0) != pdTRUE) {
        releaseAudioSlot(slot);
        audio_dropped_.fetch_add(1);
        live_stats::note_audio_dropped();
        return true;
    }
    if (header.pts_us > last_pts_us_.load()) last_pts_us_.store(header.pts_us);
    state_.store(StreamState::Playing);
    return true;
}

void LiveStreamScreen::audioLoop() {
    bool opened = false;
    bool output_failed = false;
    int64_t stats_start_us = esp_timer_get_time();
    int64_t stats_write_us = 0;
    int64_t stats_max_write_us = 0;
    uint32_t stats_packets = 0;
    int64_t prebuffer_since_us = 0;
    while (!stream_quit_.load()) {
        if (paused_.load()) {
            if (opened) {
                audio_output_close();
                opened = false;
            }
            prebuffer_since_us = 0;
            vTaskDelay(pdMS_TO_TICKS(kPumpWaitMs));
            continue;
        }
        if (!opened && !output_failed && audio_ready_) {
            const UBaseType_t queued = uxQueueMessagesWaiting(audio_ready_);
            const int64_t now = esp_timer_get_time();
            if (queued == 0) {
                prebuffer_since_us = 0;
            } else if (queued < kAudioPrebufferPackets) {
                if (!prebuffer_since_us) prebuffer_since_us = now;
                if (now - prebuffer_since_us < kAudioPrebufferWaitUs) {
                    vTaskDelay(pdMS_TO_TICKS(5));
                    continue;
                }
            } else {
                prebuffer_since_us = 0;
            }
        }
        AudioPacket packet;
        if (xQueueReceive(audio_ready_, &packet, pdMS_TO_TICKS(kPumpWaitMs)) != pdTRUE) continue;
        if (paused_.load()) {
            if (opened) {
                audio_output_close();
                opened = false;
            }
            while (paused_.load() && !stream_quit_.load()) {
                vTaskDelay(pdMS_TO_TICKS(kPumpWaitMs));
            }
            if (stream_quit_.load()) {
                releaseAudioSlot(packet.slot);
                break;
            }
            prebuffer_since_us = 0;
        }
        Slot &slot = audio_slots_[packet.slot];
        if (packet.generation != generation_.load() || output_failed) {
            releaseAudioSlot(packet.slot);
            continue;
        }

        const int64_t due_us = packet.due_us + paused_total_us_.load();
        if (!opened) {
            const int64_t now = esp_timer_get_time();
            if (due_us > now + 2000) {
                vTaskDelay(pdMS_TO_TICKS((due_us - now) / 1000));
            }
            const esp_err_t err = audio_output_open(live_stream::kPcmSampleRate,
                                                    live_stream::kPcmBits,
                                                    live_stream::kPcmChannels,
                                                    AudioContent::Video);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "live audio open failed: %s", esp_err_to_name(err));
                output_failed = true;
                releaseAudioSlot(packet.slot);
                continue;
            }
            opened = true;
            ESP_LOGI(TAG, "audio output open: %u Hz, %u ch, %u bit",
                     (unsigned)live_stream::kPcmSampleRate, (unsigned)live_stream::kPcmChannels,
                     (unsigned)live_stream::kPcmBits);
        } else {
            const int64_t now = esp_timer_get_time();
            if (due_us > now + kAudioGapWakeUs) {
                vTaskDelay(pdMS_TO_TICKS((due_us - now) / 1000));
            }
        }

        slot.state.store(SlotState::Presented);
        const int64_t write_start_us = esp_timer_get_time();
        const esp_err_t err = audio_output_write(slot.data, packet.len);
        live_stats::note_audio_presented(packet.pts_us);
        const int64_t write_cost_us = esp_timer_get_time() - write_start_us;
        stats_write_us += write_cost_us;
        if (write_cost_us > stats_max_write_us) stats_max_write_us = write_cost_us;
        stats_packets++;
        if (write_start_us - stats_start_us >= 5000000) {
            size_t hw_frames = 0;
            bsp_audio_get_queued(&hw_frames);
            ESP_LOGI(TAG,
                     "audio stats: %u packets %.1f/s, write avg %.2f ms max %.2f ms, queue %u, hw %u frames, drops %u",
                     (unsigned)stats_packets,
                     stats_packets * 1000000.0 / (write_start_us - stats_start_us),
                     stats_packets ? stats_write_us / 1000.0 / stats_packets : 0.0,
                     stats_max_write_us / 1000.0, (unsigned)uxQueueMessagesWaiting(audio_ready_),
                     (unsigned)hw_frames, (unsigned)audio_dropped_.load());
            stats_start_us = write_start_us;
            stats_write_us = 0;
            stats_max_write_us = 0;
            stats_packets = 0;
        }
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "live audio write failed: %s", esp_err_to_name(err));
            output_failed = true;
            opened = false;
            audio_output_close();
        }
        releaseAudioSlot(packet.slot);
    }
    if (opened) audio_output_close();
}

void LiveStreamScreen::dropOldestAudio() {
    AudioPacket oldest;
    if (xQueueReceive(audio_ready_, &oldest, 0) != pdTRUE) return;
    releaseAudioSlot(oldest.slot);
    const uint32_t dropped = audio_dropped_.fetch_add(1) + 1;
    live_stats::note_audio_dropped();
    if (dropped == 1 || dropped % 25 == 0) {
        ESP_LOGW(TAG, "audio packet dropped (%u total, oldest due %+lld ms)",
                 (unsigned)dropped,
                 (long long)((oldest.due_us - esp_timer_get_time()) / 1000));
    }
}

void LiveStreamScreen::releaseAudioSlot(int slot) {
    if (slot < 0 || slot >= static_cast<int>(kAudioSlots)) {
        ESP_LOGE(TAG, "invalid audio slot release %d", slot);
        return;
    }
    const SlotState previous = audio_slots_[slot].state.exchange(SlotState::Free);
    if (previous == SlotState::Free) {
        ESP_LOGE(TAG, "duplicate release of audio slot %d", slot);
        return;
    }
    if (audio_free_ && xQueueSend(audio_free_, &slot, 0) != pdTRUE) {
        ESP_LOGE(TAG, "free audio slot queue overflow for slot %d", slot);
    }
}

void LiveStreamScreen::pumpLoop() {
    while (!stream_quit_.load()) {
        if (paused_.load()) {
            vTaskDelay(pdMS_TO_TICKS(kPumpWaitMs));
            continue;
        }
        Reset reset = {};
        bool have_reset = false;
        while (xQueueReceive(resets_, &reset, 0) == pdTRUE) have_reset = true;
        if (have_reset && reset.generation == generation_.load()) {
            video_presenter_flush();
        }
        if (stream_quit_.load()) break;

        VideoPacket packet;
        if (xQueueReceive(ready_, &packet, pdMS_TO_TICKS(kPumpWaitMs)) != pdTRUE) continue;
        if (paused_.load()) {
            while (paused_.load() && !stream_quit_.load()) {
                vTaskDelay(pdMS_TO_TICKS(kPumpWaitMs));
            }
            if (stream_quit_.load()) {
                releaseSlot(packet.slot);
                break;
            }
        }
        slots_[packet.slot].state.store(SlotState::Pump);
        if (packet.generation != generation_.load()) {
            releaseSlot(packet.slot);
            continue;
        }

        Slot &slot = slots_[packet.slot];
        slot.state.store(SlotState::Presented);
        const int64_t due_us = packet.due_us + paused_total_us_.load();
        // pass packet.pts_us through to the presenter; live_stats video-presented
        // counters are fed in onPresenterFramePresented at real draw/present time
        // rather than here at queue submit (submit ran ~4 frames / ~300 ms ahead
        // of on-glass draw and also counted frames later dropped by the presenter).
        if (!video_presenter_submit(slot.data, packet.len, releaseFrame, &slot, true,
                                    due_us, packet.pts_us)) {
            releaseSlot(packet.slot);
            live_stats::note_video_dropped();
        }
    }
}

void LiveStreamScreen::releaseFrame(void *ctx) {
    auto *slot = static_cast<Slot *>(ctx);
    slot->owner->releaseSlot(slot->index);
}

void LiveStreamScreen::releaseSlot(int slot) {
    if (slot < 0 || slot >= static_cast<int>(kSlots)) {
        ESP_LOGE(TAG, "invalid slot release %d", slot);
        return;
    }
    const SlotState previous = slots_[slot].state.exchange(SlotState::Free);
    if (previous == SlotState::Free) {
        ESP_LOGE(TAG, "duplicate release of slot %d", slot);
        return;
    }
    if (free_slots_ && xQueueSend(free_slots_, &slot, 0) != pdTRUE) {
        ESP_LOGE(TAG, "free slot queue overflow for slot %d", slot);
    }
}

void LiveStreamScreen::setError(const std::string &message) {
    {
        std::lock_guard<std::mutex> guard(stream_lock_);
        stream_error_ = message;
    }
    state_.store(StreamState::Error);
    ESP_LOGW(TAG, "%s", message.c_str());
}

std::string LiveStreamScreen::streamError() const {
    std::lock_guard<std::mutex> guard(stream_lock_);
    return stream_error_;
}

void LiveStreamScreen::tick() {
    if (greeting_) {
        tickGreeting();
        return;
    }
    if (state_.load() == StreamState::Ended) {
        refresh();
        if (ended_at_us_ && esp_timer_get_time() - ended_at_us_ > 1500000) {
            ended_at_us_ = 0;
            lv_async_call([this] {
                if (s_active == this) screen_manager.pop();
            });
        }
        return;
    }
    if (eco_screen::is_active()) return;
    refresh();
    if (mode_ != UiMode::Bars || state_.load() != StreamState::Playing || paused_.load()) return;
    if (lv_display_get_inactive_time(nullptr) < kAutoHideMs) return;
    setMode(UiMode::Hidden);
}

void LiveStreamScreen::tickGreeting() {
    refresh();
    if (!ui_) {
        scheduleGreetingPop("overlay_lost");
        return;
    }
    const StreamState stream_state = state_.load();
    const int64_t now = esp_timer_get_time();
    if (stream_state == StreamState::Playing) {
        greeting_last_playing_us_ = now;
        greet::notifyGreetingPlaying();
        return;
    }
    if (stream_state == StreamState::Ended) {
        // SessionEnd (or clean peer close after Playing): hold 1.5 s like the
        // normal stream, then pop back to the exact prior screen instance.
        greet::notifyGreetingStopping("session_end");
        if (!ended_at_us_) ended_at_us_ = now;
        if (now - ended_at_us_ >= kGreetingEndedPopUs) scheduleGreetingPop("session_end");
        return;
    }
    if (stream_state == StreamState::Error) {
        // Never strand a remote greeting on an error card: stop audio/video,
        // release resources and pop to the exact prior screen after 1.5 s.
        if (!greeting_error_since_us_) greeting_error_since_us_ = now;
        greet::notifyGreetingStopping("stream_error");
        if (now - greeting_error_since_us_ >= kGreetingErrorPopUs) {
            scheduleGreetingPop("stream_error");
        }
        return;
    }
    // Offline / Listening / Connecting: allow loader/buffering up to 15 s of
    // continuous non-playing time (resets whenever Playing), then pop back.
    greeting_error_since_us_ = 0;
    if (now - greeting_last_playing_us_ >= kGreetingNotPlayingTimeoutUs) {
        scheduleGreetingPop("open_timeout");
    }
}

void LiveStreamScreen::refresh() {
    const wifi::Status status = wifi::manager().status();
    const bool online = status.state == wifi::State::Connected && !status.ip.empty();
    if (online != online_) {
        online_ = online;
        if (online) {
            std::string error;
            startStream(&error);
        } else {
            stopStream();
            state_.store(StreamState::Offline);
        }
    }

    const StreamState stream_state = state_.load();
    const std::string stream_error = streamError();
    const std::string presenter_error = presenter_started_ ? video_presenter_error() : std::string();
    const bool playing = stream_state == StreamState::Playing && presenter_error.empty();

    const bool show_loader =
        online && presenter_error.empty() &&
        (stream_state == StreamState::Listening || stream_state == StreamState::Connecting);
    const std::string title = media_title_.empty() ? kTitle : media_title_;
    std::string message;
    if (!online) {
        message = status.state == wifi::State::Off ? "Wi-Fi is off" : "Not connected to Wi-Fi";
    } else if (show_loader) {
        message.clear();
    } else if (stream_state == StreamState::Ended) {
        message = greeting_ ? "Playback finished" : "Playback finished\nReturning to Hygge shelf";
    } else if (stream_state == StreamState::Error) {
        message = stream_error.empty() ? "Live stream error" : stream_error;
    } else if (!presenter_error.empty()) {
        message = presenter_error;
    }

    if (!greeting_ && !playing && mode_ == UiMode::Hidden) setMode(UiMode::Bars);
    if (!ui_) return;

    if (title != shown_title_ && title_label_) {
        shown_title_ = title;
        lv_label_set_text(title_label_, title.c_str());
        lv_obj_set_style_text_color(title_label_, lv_color_white(), 0);
        media_top_bar_fit_title(top_bar_, title_label_);
    }
    if (show_loader) {
        if (loader_hide_timer_) {
            lv_timer_delete(loader_hide_timer_);
            loader_hide_timer_ = nullptr;
        }
        loader_completing_ = false;
        if (!loader_waiting_) {
            loader_waiting_ = true;
            if (loader_.root) {
                if (loader_.active) watching_loader_set_active(loader_, false);
                watching_loader_set_active(loader_, true);
            }
        }
        setLoaderVisible(true);
    } else if (loader_completing_) {
        if (!(online && presenter_error.empty() && stream_state == StreamState::Playing)) {
            if (loader_hide_timer_) {
                lv_timer_delete(loader_hide_timer_);
                loader_hide_timer_ = nullptr;
            }
            loader_completing_ = false;
            setLoaderVisible(false);
            watching_loader_set_active(loader_, false);
        }
    } else if (loader_waiting_ && online && presenter_error.empty() &&
               stream_state == StreamState::Playing) {
        loader_waiting_ = false;
        loader_completing_ = true;
        if (loader_.root) {
            setLoaderVisible(true);
            watching_loader_complete(loader_);
        }
        if (loader_hide_timer_) lv_timer_delete(loader_hide_timer_);
        loader_hide_timer_ = lv_timer_create([](lv_timer_t *timer) {
            auto *self = static_cast<LiveStreamScreen *>(lv_timer_get_user_data(timer));
            self->loader_hide_timer_ = nullptr;
            self->loader_completing_ = false;
            self->setLoaderVisible(false);
            lv_timer_delete(timer);
        }, 300, this);
    } else {
        loader_waiting_ = false;
        setLoaderVisible(false);
        watching_loader_set_active(loader_, false);
    }
    if (message_label_) {
        if (message != shown_message_) {
            shown_message_ = message;
            lv_label_set_text(message_label_, message.c_str());
            lv_obj_invalidate(message_label_);
        }
        // Keep the label visible even with empty text: hiding it left the old
        // black message rectangle on the overlay over the playing video.
        lv_obj_set_hidden(message_label_, false);
    }

    char detail[128];
    char elapsed[16] = "0:00";
    media_format_time(elapsed, sizeof(elapsed), last_pts_us_.load() / 1000000);
    if (stream_state == StreamState::Ended) {
        std::snprintf(detail, sizeof(detail), "Finished %s", elapsed);
    } else if (playing && paused_.load()) {
        std::snprintf(detail, sizeof(detail), "Paused %s", elapsed);
    } else if (playing && width_.load()) {
        const float actual_fps = video_presenter_fps();
        const uint32_t fps = fps_.load();
        if (actual_fps > 0.05f) {
            std::snprintf(detail, sizeof(detail), "%s / %ux%u / %.1f fps", elapsed,
                          (unsigned)width_.load(), (unsigned)height_.load(), actual_fps);
        } else if (fps) {
            std::snprintf(detail, sizeof(detail), "%s / %ux%u / %u fps", elapsed,
                          (unsigned)width_.load(), (unsigned)height_.load(), (unsigned)fps);
        } else {
            std::snprintf(detail, sizeof(detail), "%s / %ux%u", elapsed,
                          (unsigned)width_.load(), (unsigned)height_.load());
        }
    } else if (playing) {
        std::snprintf(detail, sizeof(detail), "%s", elapsed);
    } else {
        std::snprintf(detail, sizeof(detail), "TCP :5088");
    }
    if (detail_label_ && detail != shown_detail_) {
        shown_detail_ = detail;
        lv_label_set_text(detail_label_, detail);
    }
}
