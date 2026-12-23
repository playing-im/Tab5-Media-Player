/* SPDX-License-Identifier: MIT */
#pragma once
#include "screen.hpp"
#include "listening_loader.hpp"
#include "roon_loader.hpp"
#include "voice/voice_wake_avatar.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class MusicScreen : public Screen {
public:
    enum class Mode {
        Listening,
        Roon,
    };

    explicit MusicScreen(Mode mode = Mode::Listening) : mode_(mode) {}

    struct Track {
        std::string title;
        std::string artist;
        double duration = 0.0;
    };

    void build() override;
    void onEnter() override;
    void onExit() override;

    // Voice transport follows the surface that currently owns music controls.
    static bool roon_active() { return active_mode_.load() == Mode::Roon; }

private:
    static constexpr int kWidth = 1280;
    static constexpr int kHeight = 720;
    static constexpr int kListWidth = 512;
    static constexpr int kRightWidth = kWidth - kListWidth;
    static constexpr int kRightPad = 44;
    static constexpr int kRightContent = kRightWidth - 2 * kRightPad;
    static constexpr int kCoverSize = 560;
    static constexpr size_t kCoverBytes = (size_t)kCoverSize * kCoverSize * 2;

    struct State {
        bool ok = false;
        std::string source;
        std::string state;
        std::string title;
        std::string artist;
        std::string album;
        std::string source_label;
        std::string cover_key;
        std::string cover_paused_key;
        std::string message;
        std::string track_id;
        std::string window_playlist;
        std::string window_title;
        std::string window_agent;
        int window_track_count = 0;
        std::vector<Track> queue;
        int index = -1;
        bool should_play = false;
        double position = 0.0;
        double duration = 0.0;
        int volume = 60;
    };

    struct CoverImage {
        uint8_t *data = nullptr;
        ~CoverImage();
    };

    struct StateTaskContext {
        std::weak_ptr<MusicScreen> weak;
        uint32_t generation = 0;
        uint32_t serial = 0;
        std::string mode;
        std::string theme;
        std::string member;
    };

    struct CoverTaskContext {
        std::weak_ptr<MusicScreen> weak;
        uint32_t generation = 0;
        std::string key;
        std::string theme;
    };

    struct AudioTaskContext {
        std::weak_ptr<MusicScreen> weak;
        uint32_t generation = 0;
        std::string track_id;
        std::string member;
        double offset = 0.0;
        int volume = 60;
    };

    struct ControlTaskContext {
        std::weak_ptr<MusicScreen> weak;
        std::string control;
        std::string mode;
        std::string theme;
        std::string member;
        int index = -1;
        bool silent = false;
    };

    static void state_task(void *arg);
    static void cover_task(void *arg);
    static void audio_task(void *arg);
    static void control_task(void *arg);

    void schedule_state();
    void finish_state(bool ok, const std::string &body, bool from_poll = false);
    void apply_state(const State &state);
    void rebuild_queue();
    void update_queue_selection();
    void schedule_cover(const std::string &key);
    void apply_cover(std::shared_ptr<CoverImage> image, const std::string &key);
    void start_audio(const State &state);
    void stop_audio();
    void send_control(const char *control, int index = -1, bool silent = false);
    void update_progress();
    void set_status(const char *text);
    void fallback_to_default();
    bool check_idle_timeout();
    void update_loader();
    const char *mode_name() const { return mode_ == Mode::Roon ? "roon" : "listening"; }
    bool roon_mode() const { return mode_ == Mode::Roon; }
    bool can_control() const;

    lv_obj_t *list_panel_ = nullptr;
    lv_obj_t *list_ = nullptr;
    std::vector<lv_obj_t *> cards_;
    std::vector<lv_obj_t *> card_icons_;
    std::string shown_queue_;
    int scrolled_index_ = -2;

    lv_obj_t *cover_slot_ = nullptr;
    lv_obj_t *image_ = nullptr;
    lv_obj_t *gesture_ = nullptr;
    ListeningLoader loader_;
    RoonLoader roon_loader_;
    VoiceWakeAvatar wake_avatar_;
    lv_obj_t *time_row_ = nullptr;
    lv_obj_t *progress_track_ = nullptr;
    lv_obj_t *progress_fill_ = nullptr;
    lv_obj_t *time_current_ = nullptr;
    lv_obj_t *time_duration_ = nullptr;
    lv_obj_t *title_label_ = nullptr;
    lv_obj_t *artist_label_ = nullptr;
    lv_obj_t *message_label_ = nullptr;
    lv_timer_t *state_timer_ = nullptr;
    lv_timer_t *progress_timer_ = nullptr;
    lv_timer_t *notice_timer_ = nullptr;

    std::shared_ptr<CoverImage> image_owner_;
    lv_image_dsc_t dsc_ = {};

    Mode mode_ = Mode::Listening;
    static std::atomic<Mode> active_mode_;
    State state_;
    std::string control_message_;
    std::string entry_notice_;
    bool entry_notice_pending_ = true;
    bool station_ok_ = false;
    bool have_state_ = false;
    std::string theme_ = "dark";
    std::string member_ = "hygge";
    int saved_volume_ = 0;

    std::atomic<uint32_t> generation_{ 0 };
    std::atomic<uint32_t> state_serial_{ 0 };
    std::atomic<bool> state_fetching_{ false };
    int station_failures_ = 0;
    bool fallback_done_ = false;
    bool initial_state_handled_ = false;
    bool state_error_ = false;
    bool entering_ = true;
    std::string desired_cover_key_;
    std::string requested_cover_key_;
    std::string shown_cover_key_;
    std::string failed_cover_key_;
    std::atomic<bool> cover_fetching_{ false };
    std::atomic<uint32_t> cover_generation_{ 0 };

    std::atomic<uint32_t> audio_generation_{ 0 };
    std::atomic<bool> audio_stop_{ false };
    std::atomic<bool> audio_active_{ false };
    std::string audio_track_id_;

    int64_t state_at_us_ = 0;
    int64_t idle_activity_us_ = 0;
    std::string idle_track_;
    lv_point_t press_ = {};
    bool swiped_ = false;
};
