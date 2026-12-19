/* SPDX-License-Identifier: MIT */
#pragma once

#include "screen.hpp"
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

private:
    struct Poster {
        lv_image_dsc_t dsc{};
        std::vector<uint8_t> pixels;
    };

    struct Item {
        std::string id;
        std::string title;
        std::string subtitle;
        bool story = false;
        std::shared_ptr<Poster> poster;
    };

    void load_manifest();
    void rebuild_list();
    void select_tab(int tab);
    void open_settings();
    void play(const Item &item);
    static bool http_call(const char *method, const char *path, const char *body,
                          std::string *response);

    std::vector<Item> videos_;
    std::vector<Item> stories_;
    bool loaded_ = false;
    int tab_ = 0;
    std::string status_;
    lv_obj_t *tab_videos_ = nullptr;
    lv_obj_t *tab_stories_ = nullptr;
    lv_obj_t *tab_videos_label_ = nullptr;
    lv_obj_t *tab_stories_label_ = nullptr;
    lv_obj_t *list_ = nullptr;
    lv_obj_t *status_label_ = nullptr;
    lv_timer_t *retry_timer_ = nullptr;
};
