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
};
