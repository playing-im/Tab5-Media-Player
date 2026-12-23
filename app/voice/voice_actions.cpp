/* SPDX-License-Identifier: MIT */
#include "voice_actions.hpp"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "harness.h"
#include "lvgl.hpp"
#include "screen_manager.hpp"
#include "screens/hygge_shelf_screen.hpp"
#include "screens/music_screen.hpp"
#include "settings.hpp"
#include "station_client.hpp"
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

#include <cstring>
#include <memory>
#include <string>

namespace {
constexpr const char *kTAG = "voice_actions";

enum class ActionKind {
    Chooser,
    Clock,
    Planner,
    Schedule,
    Events,
    Diary,
    VideoDay,
    Quote,
    Music,
    Roon,
    Video,
    Local,
    Reading,
    Exit,
    Control,
};

struct ActionDef {
    const char *name;
    ActionKind kind;
    const char *control;  // station control verb for ActionKind::Control
};

const ActionDef kActions[] = {
    {"chooser", ActionKind::Chooser, nullptr},
    {"avatar", ActionKind::Chooser, nullptr},
    {"clock", ActionKind::Clock, nullptr},
    {"planner", ActionKind::Planner, nullptr},
    {"schedule", ActionKind::Schedule, nullptr},
    {"agenda", ActionKind::Schedule, nullptr},
    {"events", ActionKind::Events, nullptr},
    {"comingup", ActionKind::Events, nullptr},
    {"diary", ActionKind::Diary, nullptr},
    {"journal", ActionKind::Diary, nullptr},
    {"videoday", ActionKind::VideoDay, nullptr},
    {"dailyvideo", ActionKind::VideoDay, nullptr},
    {"quote", ActionKind::Quote, nullptr},
    {"music", ActionKind::Music, nullptr},
    {"listening", ActionKind::Music, nullptr},
    {"roon", ActionKind::Roon, nullptr},
    {"hifi", ActionKind::Roon, nullptr},  // compatibility for older host calls
    {"video", ActionKind::Video, nullptr},
    {"watching", ActionKind::Video, nullptr},
    {"infuse", ActionKind::Local, nullptr},
    {"local", ActionKind::Local, nullptr},
    {"reading", ActionKind::Reading, nullptr},
    {"stories", ActionKind::Reading, nullptr},
    {"story", ActionKind::Reading, nullptr},
    {"books", ActionKind::Reading, nullptr},
    {"exit", ActionKind::Exit, nullptr},
    {"play", ActionKind::Control, "play"},
    {"resume", ActionKind::Control, "play"},
    {"pause", ActionKind::Control, "pause"},
    {"playpause", ActionKind::Control, "playpause"},
    {"next", ActionKind::Control, "next"},
    {"previous", ActionKind::Control, "previous"},
    {"volumeup", ActionKind::Control, "volumeup"},
    {"louder", ActionKind::Control, "volumeup"},
    {"volumedown", ActionKind::Control, "volumedown"},
    {"quieter", ActionKind::Control, "volumedown"},
    // The station control surface has no "stop" verb; pause is the closest
    // local transport semantic.
    {"stop", ActionKind::Control, "pause"},
};

const ActionDef *find_action(const char *name) {
    if (!name) return nullptr;
    for (const auto &def : kActions) {
        if (std::strcmp(def.name, name) == 0) return &def;
    }
    return nullptr;
}

struct ControlTaskContext {
    std::string control;
    std::string mode;
};

void control_task(void *arg) {
    // Run the body in a scope so local C++ destructors execute before
    // vTaskDelete() kills the task (FreeRTOS does not unwind C++).
    auto run = [](void *arg) {
        auto *context = static_cast<ControlTaskContext *>(arg);
        const std::string control = context->control;
        const std::string mode = context->mode;
        delete context;
        const std::string theme = settings_shelf_dark() ? "dark" : "light";
        const std::string body = "{\"control\":\"" + control + "\",\"mode\":\"" + mode +
                                 "\",\"theme\":\"" + theme + "\"}";
        std::string response;
        const bool ok = station::http_call("POST", "/music/control", body.c_str(), &response);
        if (ok) {
            ESP_LOGI(kTAG, "station control %s (%s) ok", control.c_str(), mode.c_str());
        } else {
            ESP_LOGW(kTAG, "station control %s (%s) failed", control.c_str(), mode.c_str());
        }
    };
    run(arg);
#ifdef ESP_PLATFORM
    vTaskDeleteWithCaps(nullptr);
#else
    vTaskDelete(nullptr);
#endif
}

void post_control(const char *control) {
    const bool roon = MusicScreen::roon_active();
    if (settings_shelf_benben() && !roon) {
        // Benben has no listening surface to fall back to. Transport belongs
        // to Roon only while that mode owns the screen.
        ESP_LOGW(kTAG, "transport ignored: Benben Roon is not active");
        return;
    }
    const char *mode = roon ? "roon" : "listening";
    auto *context = new ControlTaskContext{control ? control : "", mode};
#ifdef ESP_PLATFORM
    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        control_task, "voice_ctl", 8192, context, 2, nullptr, tskNO_AFFINITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t created =
        xTaskCreate(control_task, "voice_ctl", 8192, context, 2, nullptr);
#endif
    if (created != pdPASS) delete context;
}

void dispatch_ui(ActionKind kind) {
    lv_lock();
    lv_async_call([kind] {
        Screen *current = screen_manager.current_screen();
        if (kind == ActionKind::Exit) {
            screen_manager.pop();
            return;
        }
        // Source ownership is exclusive: Benben has Roon, Hygge has Music.
        // Reject before top() so an invalid persona action cannot close the
        // current surface or accidentally start the other source's timetable.
        if (kind == ActionKind::Roon && !settings_shelf_benben()) {
            ESP_LOGW(kTAG, "roon rejected while Hygge is active");
            return;
        }
        if (kind == ActionKind::Music && settings_shelf_benben()) {
            ESP_LOGW(kTAG, "listening rejected while Benben is active");
            return;
        }
        // A Portal tab action on the Portal screen switches the tab in place
        // (T1): no new screen is pushed, the day/week cursor and cached views
        // stay. Anything else falls through to the usual top() + open path.
        if (current && current == PortalScreen::current()) {
            switch (kind) {
                case ActionKind::Planner: PortalScreen::current()->show_tab(PortalTab::Planner); return;
                case ActionKind::Schedule: PortalScreen::current()->show_tab(PortalTab::Schedule); return;
                case ActionKind::Events: PortalScreen::current()->show_tab(PortalTab::Events); return;
                case ActionKind::Diary: PortalScreen::current()->show_tab(PortalTab::Diary); return;
                case ActionKind::VideoDay: PortalScreen::current()->show_tab(PortalTab::Video); return;
                default: break;
            }
        }
        // The app's root screen is always HyggeShelfScreen; top() returns to
        // it from any mode screen (a no-op on the root). RTTI is disabled.
        screen_manager.top();
        auto *shelf = static_cast<HyggeShelfScreen *>(screen_manager.current_screen());
        if (!shelf) return;
        switch (kind) {
            case ActionKind::Chooser: shelf->open_avatar_chooser(); break;
            case ActionKind::Clock: shelf->open_clock(); break;
            case ActionKind::Planner: shelf->open_planner(); break;
            case ActionKind::Schedule: shelf->open_portal_tab(PortalTab::Schedule); break;
            case ActionKind::Events: shelf->open_portal_tab(PortalTab::Events); break;
            case ActionKind::Diary: shelf->open_portal_tab(PortalTab::Diary); break;
            case ActionKind::VideoDay: shelf->open_portal_tab(PortalTab::Video); break;
            case ActionKind::Quote: shelf->open_quote(); break;
            case ActionKind::Music: shelf->open_music(); break;
            case ActionKind::Roon: shelf->open_roon(); break;
            case ActionKind::Video: shelf->open_video_tab(); break;
            case ActionKind::Local: shelf->open_local_tab(); break;
            case ActionKind::Reading: shelf->open_reading_tab(); break;
            default: break;
        }
    });
    lv_unlock();
}

bool voice_cmd_harness(int argc, const char *const *argv, void *) {
    if (argc < 2) {
        harness_reply("ERR voicecmd <action>");
        return true;
    }
    if (voice_actions_invoke(argv[1])) {
        harness_reply("OK voicecmd %s", argv[1]);
    } else {
        harness_reply("ERR unknown action %s", argv[1]);
    }
    return true;
}
}  // namespace

bool voice_actions_invoke(const char *action) {
    const ActionDef *def = find_action(action);
    if (!def) return false;
#ifdef ESP_PLATFORM
    ESP_LOGI(kTAG,
             "action %s (%s) int_free=%u int_largest=%u psram_free=%u psram_largest=%u",
             action, def->name,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
#else
    ESP_LOGI(kTAG, "action %s (%s)", action, def->name);
#endif
    if (def->kind == ActionKind::Control) {
        post_control(def->control);
    } else {
        dispatch_ui(def->kind);
    }
    return true;
}

void voice_actions_register_harness() {
    harness_register("voicecmd", voice_cmd_harness, nullptr);
}
