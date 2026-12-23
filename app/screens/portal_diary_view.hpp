/* SPDX-License-Identifier: MIT */
#pragma once
#include "portal_tab_view.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

// D-C — the weekly diary as poster pages: the station renders the visitor's
// weekly diary (bearlabs.io weeks) into 1280x720 RGB565 cards with the
// existing Xiaohongshu share-card pipeline at its Tab5-only 16:9 size, and
// this view pages through them. Swipe left/right turns a page, the centre
// arrows move the week, and the top bar / avatar follow the planner's chrome.
class PortalDiaryView : public PortalTabView {
public:
    void build() override { build_view("Diary"); }
    ~PortalDiaryView() override;

protected:
    void build_content() override;
    void enter_content() override { start_meta_fetch(); }
    void exit_content() override;
    void on_swipe(int direction) override { turn_page(direction); }
    void on_center_step(int delta) override { change_week(delta); }

private:
    enum class FetchKind { Meta, Page };
    struct Meta {
        bool ok = false;
        std::string error, week, monday, card, source;
        int number = 0, year = 0, pages = 0;
    };
    struct FetchContext {
        std::weak_ptr<PortalDiaryView> weak;
        uint32_t generation = 0;
        std::string week, member;
        FetchKind kind = FetchKind::Meta;
        int page = 1;
    };

    static void fetch_task(void *arg);
    void start_meta_fetch();
    void fetch_page(int page);
    void apply_meta(std::shared_ptr<Meta> meta);
    void apply_page(uint8_t *buffer);
    void turn_page(int delta);
    void change_week(int delta);
    void update_week_label();
    void update_footer();
    void show_message(const std::string &text);

    lv_obj_t *image_ = nullptr;
    lv_obj_t *empty_label_ = nullptr;
    lv_obj_t *hint_label_ = nullptr;
    lv_obj_t *counter_label_ = nullptr;
    lv_obj_t *progress_bg_ = nullptr;
    lv_obj_t *progress_fill_ = nullptr;
    lv_image_dsc_t dsc_ = {};
    uint8_t *buffer_ = nullptr;
    std::shared_ptr<Meta> meta_;
    std::string week_request_;
    int page_index_ = 1;
    std::atomic<uint32_t> generation_{ 0 };
    std::atomic<bool> loading_{ false };
};
