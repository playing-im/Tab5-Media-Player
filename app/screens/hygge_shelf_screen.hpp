/* SPDX-License-Identifier: MIT */
#pragma once

#include "portal_screen.hpp"
#include "screen.hpp"
#include "station_client.hpp"
#include "watching_loader.hpp"
#include "widgets.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class HyggeShelfScreen : public Screen {
public:
    void build() override;
    void onEnter() override;
    void onAppear() override;
    void onExit() override;

    // Mode entry points, also used by local voice-action routing.
    void open_clock();
    void open_planner();
    void open_backlog();
    void open_portal_tab(PortalTab tab);
    void open_music();
    void open_roon();
    void open_quote();
    void open_avatar_chooser();
    void open_video_tab();
    void open_local_tab();
    void open_reading_tab();

private:
    struct Poster {
        lv_image_dsc_t dsc{};
        std::vector<uint8_t> pixels;
        uint16_t width = 0;
        uint16_t height = 0;
    };

    struct Item {
        std::string id;
        std::string title;
        std::string subtitle;
        std::string kind;
        bool story = false;
        bool collection = false;
        int item_count = 0;
        int season_count = 0;
        std::shared_ptr<Poster> poster;
    };

    struct CollectionFrame {
        std::string id;
        std::string title;
        std::vector<Item> items;
        int page = 0;
    };

    struct LoadedShelf {
        std::string member;
        std::vector<Item> videos;
        std::vector<Item> local;
        std::vector<Item> stories;
        int labs_count = 0;
        int roon_count = 0;
        std::string status;
        bool ok = false;
    };

    struct LoadTaskContext {
        std::weak_ptr<HyggeShelfScreen> weak;
        std::string member;
    };

    struct HealthTaskContext {
        std::weak_ptr<HyggeShelfScreen> weak;
    };

    struct QuotePrefetchContext {
        std::weak_ptr<HyggeShelfScreen> weak;
        std::string theme;
    };

    struct Palette {
        uint32_t bg;
        uint32_t card;
        uint32_t text;
        uint32_t muted;
        uint32_t accent;
        uint32_t accent_text;
        uint32_t error;
    };

    struct ZoneOption {
        std::string zone_id;
        std::string display_name;
        bool selected = false;
    };

    struct RoonZonesTaskContext {
        std::weak_ptr<HyggeShelfScreen> weak;
        std::string member;
        uint32_t generation = 0;
    };

    struct RoonZoneSelectTaskContext {
        std::weak_ptr<HyggeShelfScreen> weak;
        std::string member;
        std::string zone_id;
        std::string theme;
    };

    struct MusicCountsTaskContext {
        std::weak_ptr<HyggeShelfScreen> weak;
        std::string member;
        uint32_t generation = 0;
    };

    void start_loading();
    void finish_loading(std::shared_ptr<LoadedShelf> result);
    static void load_task(void *arg);
    static std::shared_ptr<LoadedShelf> fetch_shelf(const std::string &member);
    void schedule_health_check();
    void finish_health_check(bool healthy, station::CallStatus status);
    void update_voice_blink();
    void start_voice_miss();
    static void health_task(void *arg);
    void schedule_quote_prefetch();
    static void quote_prefetch_task(void *arg);
    static void attach_poster(Item &item, uint16_t width, uint16_t height);
    void rebuild_list();
    void rebuild_toolbar();
    void fade_out_error_bubble();
    void apply_theme();
    void toggle_theme();
    void select_tab(int tab);
    void change_page(int delta);
    void open_settings();
    void open_persona_menu();
    void open_music_menu();
    void open_video_menu();
    void open_roon_zone_picker();
    void schedule_roon_zones(uint32_t generation);
    static void roon_zones_task(void *arg);
    void finish_roon_zones(bool ok, const std::string &body, uint32_t generation);
    void select_roon_zone(const std::string &zone_id);
    static void roon_zone_select_task(void *arg);
    void finish_roon_zone_select(bool ok, const std::string &body);
    static int fetch_music_queue_count(const std::string &member, const char *mode);
    void schedule_music_counts_refresh();
    static void music_counts_task(void *arg);
    void finish_music_counts_refresh(const std::string &member, uint32_t generation,
                                     int labs_count, int roon_count);
    void select_member(const std::string &member);
    void open_collection(const Item &item);
    void close_collection();
    void play(const Item &item);
    bool in_collection() const { return !collections_.empty(); }
    const Palette &palette() const;
    int page_size() const;
    int page_count() const;
    int &current_page();
    std::vector<Item> &current_items();
    const std::vector<Item> &current_items() const;
    static bool http_call(const char *method, const char *path, const char *body,
                          std::string *response, int timeout_s = 4,
                          station::CallStatus *status = nullptr);

    std::vector<Item> videos_;
    std::vector<Item> stories_;
    std::vector<Item> local_;
    std::vector<CollectionFrame> collections_;
    int labs_count_ = 0;
    int roon_count_ = 0;
    int pages_[3] = { 0, 0, 0 };
    bool loaded_ = false;
    bool loading_ = false;
    bool dark_ = false;
    int tab_ = 0;
    std::string member_ = "hygge";
    std::string requested_member_ = "hygge";
    std::string status_;

    lv_obj_t *toolbar_ = nullptr;
    lv_obj_t *tabs_ = nullptr;
    lv_obj_t *playlist_header_ = nullptr;
    lv_obj_t *playlist_back_icon_ = nullptr;
    lv_obj_t *playlist_title_label_ = nullptr;
    lv_obj_t *tab_buttons_[3] = {};
    lv_obj_t *tab_icons_[3] = {};
    lv_obj_t *tab_counts_[3] = {};
    lv_obj_t *status_label_ = nullptr;
    lv_obj_t *error_bubble_ = nullptr;
    lv_obj_t *error_label_ = nullptr;
    lv_obj_t *page_box_ = nullptr;
    lv_obj_t *page_prev_ = nullptr;
    lv_obj_t *page_next_ = nullptr;
    lv_obj_t *page_prev_icon_ = nullptr;
    lv_obj_t *page_next_icon_ = nullptr;
    lv_obj_t *page_label_ = nullptr;
    lv_obj_t *avatar_ = nullptr;
    lv_obj_t *avatar_image_ = nullptr;
    lv_obj_t *voice_miss_ring_ = nullptr;
    lv_obj_t *list_ = nullptr;
    WatchingLoader loader_;
    lv_timer_t *retry_timer_ = nullptr;
    lv_timer_t *reveal_timer_ = nullptr;
    lv_timer_t *error_hide_timer_ = nullptr;
    lv_timer_t *health_timer_ = nullptr;
    lv_timer_t *voice_timer_ = nullptr;
    lv_obj_t *zone_pop_ = nullptr;
    uint32_t zone_fetch_generation_ = 0;
    uint32_t music_counts_generation_ = 0;
    bool voice_listening_ = false;
    bool voice_blink_on_ = false;
    bool voice_miss_active_ = false;
    bool voice_miss_blink_on_ = false;
    uint32_t voice_miss_until_ms_ = 0;
    unsigned voice_miss_count_ = 0;
    bool error_bubble_shown_ = false;
    int health_failures_ = 0;
    bool health_checking_ = false;
    uint32_t health_check_started_ms_ = 0;
    bool quote_prefetching_ = false;
    std::string shown_error_;
    std::string health_error_;
};
