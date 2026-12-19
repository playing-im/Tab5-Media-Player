/* SPDX-License-Identifier: MIT */
#include "hygge_shelf_screen.hpp"

#include "live_stream_screen.hpp"
#include "screen_manager.hpp"
#include "ui_font.hpp"
#include "wifi_manager.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

static constexpr const char *kStationHost = "192.168.31.242";
static constexpr uint16_t kStationPort = 5090;
static constexpr const char *kTitle = "Hygge";

static const lv_font_t *body_font() {
    const lv_font_t *font = lv_widgets_font(LV_WIDGETS_FONT_BODY);
    return font ? font : &lv_font_montserrat_24;
}

static std::string json_string(const std::string &object, const char *key) {
    const std::string needle = std::string("\"") + key + "\":";
    const std::size_t at = object.find(needle);
    if (at == std::string::npos) return {};
    std::size_t pos = at + needle.size();
    while (pos < object.size() && object[pos] == ' ') pos++;
    if (pos >= object.size() || object[pos] != '"') return {};
    pos++;
    std::string out;
    while (pos < object.size() && object[pos] != '"') {
        if (object[pos] == '\\' && pos + 1 < object.size()) {
            pos++;
            if (object[pos] == 'n' || object[pos] == 'r' || object[pos] == 't') {
                out.push_back(' ');
            } else if (object[pos] == 'u' && pos + 4 < object.size()) {
                // Keep a visible placeholder for non-ASCII escapes; escaped
                // titles are rare in the public manifest (UTF-8 stays literal).
                out += "?";
                pos += 4;
            } else {
                out.push_back(object[pos]);
            }
        } else {
            out.push_back(object[pos]);
        }
        pos++;
    }
    return out;
}

static int json_int(const std::string &object, const char *key, int fallback) {
    const std::string needle = std::string("\"") + key + "\":";
    const std::size_t at = object.find(needle);
    if (at == std::string::npos) return fallback;
    return std::atoi(object.c_str() + at + needle.size());
}

static std::vector<std::string> json_objects(const std::string &body, const char *section) {
    std::vector<std::string> objects;
    const std::string needle = std::string("\"") + section + "\":";
    const std::size_t at = body.find(needle);
    if (at == std::string::npos) return objects;
    std::size_t pos = body.find('[', at);
    if (pos == std::string::npos) return objects;
    bool in_string = false;
    bool escaped = false;
    int depth = 0;
    std::size_t start = std::string::npos;
    for (; pos < body.size(); pos++) {
        const char c = body[pos];
        if (in_string) {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') in_string = false;
            continue;
        }
        if (c == '"') {
            in_string = true;
        } else if (c == '{') {
            if (depth++ == 0) start = pos;
        } else if (c == '}') {
            if (--depth == 0 && start != std::string::npos) {
                objects.push_back(body.substr(start, pos - start + 1));
                start = std::string::npos;
            }
        } else if (c == ']' && depth == 0) {
            break;
        }
    }
    return objects;
}

void HyggeShelfScreen::build() {
    lv_obj_set_style_bg_color(root_, lv_color_hex(0xf3efe7), 0);
    lv_obj_set_style_bg_opa(root_, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(root_, 28, 0);
    lv_obj_set_flex_flow(root_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(root_, 18, 0);
    lv_obj_set_scrollable(root_, false);

    lv_obj_t *header = lv_container_create(root_, lv_color_hex(0xf3efe7));
    lv_obj_set_size(header, LV_PCT(100), 72);
    lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(header, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_all(header, 0, 0);
    lv_obj_t *title = lv_label_create(header);
    lv_label_set_text(title, kTitle);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_38, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(0x1e1b16), 0);
    status_label_ = lv_label_create(header);
    lv_obj_set_style_text_font(status_label_, body_font(), 0);
    lv_obj_set_style_text_color(status_label_, lv_color_hex(0x6b6257), 0);
    lv_label_set_text(status_label_, "Loading Hygge shelf...");

    lv_obj_t *tabs = lv_container_create(root_, lv_color_hex(0xf3efe7));
    lv_obj_set_size(tabs, LV_PCT(100), 72);
    lv_obj_set_flex_flow(tabs, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_all(tabs, 0, 0);
    lv_obj_set_style_pad_column(tabs, 16, 0);

    auto make_tab = [&](const char *text, int index) {
        lv_obj_t *button = lv_button_create(tabs);
        lv_obj_set_size(button, 220, 64);
        lv_obj_set_style_radius(button, 18, 0);
        lv_obj_t *label = lv_label_create(button);
        lv_label_set_text(label, text);
        lv_obj_center(label);
        lv_obj_set_style_text_font(label, body_font(), 0);
        lv_obj_add_event_fn(button, LV_EVENT_CLICKED, [this, index](lv_event_t *) {
            select_tab(index);
        });
        if (index == 0) tab_videos_label_ = label;
        else tab_stories_label_ = label;
        return button;
    };
    tab_videos_ = make_tab("Videos", 0);
    tab_stories_ = make_tab("Stories", 1);

    list_ = lv_obj_create(root_);
    lv_obj_set_width(list_, LV_PCT(100));
    lv_obj_set_flex_grow(list_, 1);
    lv_obj_set_flex_flow(list_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(list_, 8, 0);
    lv_obj_set_style_pad_row(list_, 12, 0);
    lv_obj_set_style_bg_color(list_, lv_color_hex(0xf3efe7), 0);
    lv_obj_set_style_border_width(list_, 0, 0);
    lv_obj_set_scroll_dir(list_, LV_DIR_VER);
}

void HyggeShelfScreen::onEnter() {
    if (!loaded_) load_manifest();
    rebuild_list();
    if (!loaded_ && !retry_timer_) {
        retry_timer_ = lv_timer_create([](lv_timer_t *timer) {
            auto *self = static_cast<HyggeShelfScreen *>(lv_timer_get_user_data(timer));
            if (self->loaded_) {
                lv_timer_pause(timer);
                return;
            }
            self->load_manifest();
            self->rebuild_list();
            if (self->loaded_) lv_timer_pause(timer);
        }, 2500, this);
    }
}

void HyggeShelfScreen::onExit() {
    if (retry_timer_) {
        lv_timer_delete(retry_timer_);
        retry_timer_ = nullptr;
    }
}

bool HyggeShelfScreen::http_call(const char *method, const char *path, const char *body,
                                 std::string *response) {
    const int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) return false;
    timeval timeout = { 4, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_port = htons(kStationPort);
    inet_pton(AF_INET, kStationHost, &address.sin_addr);
    if (connect(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) != 0) {
        close(fd);
        return false;
    }
    const std::string payload = body ? body : "";
    std::string request = std::string(method) + " " + path + " HTTP/1.0\r\nHost: " +
                          kStationHost + "\r\nConnection: close\r\n";
    if (body) {
        request += "Content-Type: application/json\r\nContent-Length: " +
                   std::to_string(payload.size()) + "\r\n";
    }
    request += "\r\n" + payload;
    std::size_t sent = 0;
    while (sent < request.size()) {
        const ssize_t n = send(fd, request.data() + sent, request.size() - sent, 0);
        if (n <= 0) {
            close(fd);
            return false;
        }
        sent += static_cast<std::size_t>(n);
    }
    std::string raw;
    char buffer[2048];
    while (raw.size() < 256 * 1024) {
        const ssize_t n = recv(fd, buffer, sizeof(buffer), 0);
        if (n <= 0) break;
        raw.append(buffer, static_cast<std::size_t>(n));
    }
    close(fd);
    const std::size_t split = raw.find("\r\n\r\n");
    if (split == std::string::npos) return false;
    const std::string headers = raw.substr(0, split);
    *response = raw.substr(split + 4);
    return headers.find(" 200 ") != std::string::npos ||
           headers.find(" 202 ") != std::string::npos;
}

void HyggeShelfScreen::load_manifest() {
    videos_.clear();
    stories_.clear();
    std::string body;
    if (!http_call("GET", "/manifest", nullptr, &body)) {
        status_ = "Start the Hygge station on 192.168.31.242:5090";
        return;
    }
    for (const std::string &row : json_objects(body, "videos")) {
        Item item;
        item.id = json_string(row, "id");
        item.title = json_string(row, "title");
        item.subtitle = json_string(row, "author");
        if (item.title.empty()) item.title = "Untitled";
        if (item.subtitle.empty()) item.subtitle = "Hygge";
        if (!item.id.empty()) videos_.push_back(std::move(item));
    }
    for (const std::string &row : json_objects(body, "stories")) {
        Item item;
        item.id = json_string(row, "id");
        item.title = json_string(row, "title");
        if (item.title.empty()) item.title = "Untitled";
        item.subtitle = "Audio story / " + std::to_string(json_int(row, "page_count", 0)) +
                        " pages";
        item.story = true;
        if (!item.id.empty()) stories_.push_back(std::move(item));
    }
    if (videos_.empty() && stories_.empty()) {
        status_ = "Shelf is empty";
        return;
    }
    loaded_ = true;
}

void HyggeShelfScreen::select_tab(int tab) {
    if (tab == tab_) return;
    tab_ = tab;
    rebuild_list();
}

void HyggeShelfScreen::rebuild_list() {
    if (!list_) return;
    lv_obj_clean(list_);
    const bool videos_tab = tab_ == 0;
    lv_obj_set_style_bg_color(tab_videos_, lv_color_hex(videos_tab ? 0x2f6f4e : 0xffffff), 0);
    lv_obj_set_style_bg_color(tab_stories_, lv_color_hex(!videos_tab ? 0x2f6f4e : 0xffffff), 0);
    lv_obj_set_style_bg_opa(tab_videos_, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_opa(tab_stories_, LV_OPA_COVER, 0);
    if (tab_videos_label_) {
        lv_obj_set_style_text_color(tab_videos_label_,
                                    lv_color_hex(videos_tab ? 0xffffff : 0x1e1b16), 0);
    }
    if (tab_stories_label_) {
        lv_obj_set_style_text_color(tab_stories_label_,
                                    lv_color_hex(!videos_tab ? 0xffffff : 0x1e1b16), 0);
    }

    const auto &items = videos_tab ? videos_ : stories_;
    if (status_label_) {
        if (!status_.empty() && !loaded_) {
            lv_label_set_text(status_label_, status_.c_str());
        } else {
            const std::string summary =
                std::to_string(videos_.size()) + " videos / " + std::to_string(stories_.size()) +
                " stories";
            lv_label_set_text(status_label_, summary.c_str());
        }
    }
    if (items.empty()) {
        lv_obj_t *empty = lv_label_create(list_);
        lv_obj_set_style_text_font(empty, body_font(), 0);
        lv_label_set_text(empty, loaded_ ? "No approved items" : status_.c_str());
        return;
    }
    for (const Item &item : items) {
        lv_obj_t *row = lv_button_create(list_);
        lv_obj_set_size(row, LV_PCT(100), 86);
        lv_obj_set_style_radius(row, 18, 0);
        lv_obj_set_style_bg_color(row, lv_color_white(), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_pad_hor(row, 24, 0);
        lv_obj_set_style_pad_ver(row, 10, 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START,
                              LV_FLEX_ALIGN_CENTER);
        lv_obj_t *name = lv_label_create(row);
        lv_obj_set_width(name, LV_PCT(100));
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        lv_label_set_text(name, item.title.c_str());
        lv_obj_set_style_text_font(name, body_font(), 0);
        lv_obj_set_style_text_color(name, lv_color_hex(0x1e1b16), 0);
        lv_obj_t *sub = lv_label_create(row);
        lv_obj_set_style_text_font(sub, body_font(), 0);
        lv_obj_set_style_text_color(sub, lv_color_hex(0x6b6257), 0);
        lv_label_set_text(sub, item.subtitle.c_str());
        lv_obj_add_event_fn(row, LV_EVENT_CLICKED, [this, item](lv_event_t *) {
            play(item);
        });
    }
}

void HyggeShelfScreen::play(const Item &item) {
    const wifi::Status wifi = wifi::manager().status();
    if (wifi.state != wifi::State::Connected || wifi.ip.empty()) {
        status_ = "Connect Wi-Fi in Settings first";
        rebuild_list();
        return;
    }
    if (status_label_) lv_label_set_text(status_label_, "Starting playback...");
    const std::string payload = "{\"id\":\"" + item.id + "\",\"device_ip\":\"" + wifi.ip + "\"}";
    std::string response;
    if (!http_call("POST", "/play", payload.c_str(), &response)) {
        status_ = "Station could not start playback";
        rebuild_list();
        return;
    }
    status_.clear();
    screen_manager.push(std::make_shared<LiveStreamScreen>());
}
