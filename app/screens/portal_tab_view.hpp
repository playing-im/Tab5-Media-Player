/* SPDX-License-Identifier: MIT */
#pragma once
#include "screen.hpp"
#include "voice/voice_wake_avatar.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// One Portal tab's shared chrome, exactly the planner screen's rules:
// full-screen content over the shelf, an 80 px top bar with two separate
// targets left (back chevron and the section-menu icon), a centre group with
// two arrows and a label, the 56 px wake-avatar overlay at the top right, and
// the bar + centre group hidden by default — a tap reveals them for 7 s, a
// downward swipe returns to the shelf. Derived views draw their content in
// build_content() and answer taps, horizontal swipes and the centre arrows.
class PortalTabView : public Screen {
public:
    void set_on_chrome(std::function<void(bool)> callback) { on_chrome_ = std::move(callback); }
    void set_on_avatar_click(std::function<void()> callback) { on_avatar_click_ = std::move(callback); }
    void set_on_menu(std::function<void(lv_obj_t *)> callback) { on_menu_ = std::move(callback); }
    void set_chrome_held(bool held);

    void onEnter() override;
    void onExit() override;
    void onAppear() override;

protected:
    struct DetailLine {
        std::string text;
        bool muted = true;
    };

    /** Build root, gesture, bar, centre group, avatar, then build_content().
     *  When menu_icon is set, the top bar draws the Portal bar (separate back
     *  chevron and section-menu icon) instead of the merged "< Title" button. */
    void build_view(const char *title, const char *menu_icon = nullptr);

    virtual void build_content() = 0;
    virtual void enter_content() {}
    virtual void exit_content() {}
    /** Return true when the tap was consumed (e.g. a block opened a sheet). */
    virtual bool on_tap(const lv_point_t &point) { (void)point; return false; }
    /** Horizontal swipe: +1 right, -1 left. */
    virtual void on_swipe(int direction) { (void)direction; }
    /** Centre-group arrow: -1 previous, +1 next. */
    virtual void on_center_step(int delta) { (void)delta; }
    /** Claim a vertical drag (e.g. a scrollable list) instead of treating it
     *  as the swipe-down back gesture. Return true to own the gesture. */
    virtual bool begin_vertical_drag(const lv_point_t &press, const lv_point_t &point) {
        (void)press;
        (void)point;
        return false;
    }
    virtual void on_vertical_drag(const lv_point_t &point) { (void)point; }

    void set_center_text(const std::string &text);
    void show_chrome();
    void hide_chrome();
    bool chrome_visible() const { return chrome_visible_; }
    void open_detail(const std::string &type, const std::string &title,
                     const std::vector<DetailLine> &lines, const std::string &status = "");
    void close_detail();

    lv_obj_t *bar_ = nullptr;
    lv_obj_t *center_group_ = nullptr;
    lv_obj_t *center_label_ = nullptr;
    lv_obj_t *gesture_ = nullptr;
    lv_obj_t *detail_ = nullptr;
    VoiceWakeAvatar wake_avatar_;
    std::string title_;

private:
    std::function<void(bool)> on_chrome_;
    std::function<void()> on_avatar_click_;
    std::function<void(lv_obj_t *)> on_menu_;
    lv_timer_t *chrome_timer_ = nullptr;
    bool chrome_visible_ = false;
    bool chrome_held_ = false;
    uint32_t chrome_until_ms_ = 0;
    bool swiped_ = false;
    bool vertical_drag_ = false;
    lv_point_t press_ = {};
};
