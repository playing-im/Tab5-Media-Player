/* SPDX-License-Identifier: MIT */
#pragma once
#include "screen.hpp"
#include <functional>
#include <string>
#include <utility>

class AvatarChooserScreen : public Screen {
public:
    explicit AvatarChooserScreen(std::function<void(const std::string &)> on_select)
        : on_select_(std::move(on_select)) {}
    void build() override;

private:
    std::function<void(const std::string &)> on_select_;
    lv_obj_t *avatar_slots_[2] = {nullptr, nullptr};
    lv_obj_t *avatar_placeholders_[2] = {nullptr, nullptr};

    void start_activity_avatars();
};
