/* SPDX-License-Identifier: MIT */

#include "greet.hpp"

#include <atomic>
#include <memory>
#include <mutex>
#include <utility>

#include "live/live_stream_protocol.hpp"
#include "lvgl.hpp"
#include "screen_manager.hpp"
#include "screens/live_stream_screen.hpp"

namespace greet {
namespace {

enum class State : uint8_t { Idle, Opening, Playing, Stopping };

std::mutex mu;
State state = State::Idle;
std::string kind = "manual";
std::string request_id;
std::string reason;
uint64_t seq = 0;
std::weak_ptr<LiveStreamScreen> screen;
std::atomic<bool> stream_listening{ false };
std::atomic<int> live_screen_count{ 0 };
std::atomic<int> greeting_ui_mode{ 0 };

const char *stateName(State value) {
    switch (value) {
        case State::Idle: return "idle";
        case State::Opening: return "opening";
        case State::Playing: return "playing";
        case State::Stopping: return "stopping";
    }
    return "idle";
}

std::string jsonEscape(const std::string &text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (const unsigned char ch : text) {
        switch (ch) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            default:
                if (ch < 0x20) {
                    static const char hex[] = "0123456789abcdef";
                    out += "\\u00";
                    out.push_back(hex[(ch >> 4) & 0xF]);
                    out.push_back(hex[ch & 0xF]);
                } else {
                    out.push_back(static_cast<char>(ch));
                }
                break;
        }
    }
    return out;
}

// Caller holds mu.
std::string statusObjectJsonLocked() {
    std::string out = "{\"state\":\"";
    out += stateName(state);
    out += "\",\"kind\":\"" + jsonEscape(kind) + "\",\"request_id\":\"" +
           jsonEscape(request_id) + "\",\"port\":" +
           std::to_string(live_stream::kPort) + ",\"screen_listening\":" +
           (stream_listening.load() ? "true" : "false") + ",\"screen_present\":" +
           (live_screen_count.load() > 0 ? "true" : "false") + ",\"ui_mode\":\"" +
           (greeting_ui_mode.load() == 1 ? "bars" : greeting_ui_mode.load() == 2 ? "settings" : "hidden") +
           "\",\"reason\":\"" + jsonEscape(reason) + "\"}";
    return out;
}

// Runs on the LVGL thread. Pushes the greeting LiveStreamScreen if this request
// is still the current Opening session and no other LiveStreamScreen appeared.
void openOnLvgl(uint64_t my_seq, const std::string &my_kind) {
    {
        std::lock_guard<std::mutex> lock(mu);
        if (state != State::Opening || seq != my_seq) {
            if (state == State::Stopping && seq == my_seq) state = State::Idle;
            return;
        }
        if (live_screen_count.load() > 0) {
            reason = "live_stream_busy";
            state = State::Idle;
            return;
        }
    }

    // Build the object outside mu; nothing LVGL-side touches `next` yet.
    // Loader accent matches LiveStreamScreen's default amber; story=false so
    // eco_screen::playback_begin keeps the panel awake for the whole greeting.
    const char *label = my_kind == "tts" ? "Greeting (TTS)"
                       : my_kind == "expression" ? "Greeting (expression)"
                                                 : "Greeting";
    auto next = std::make_shared<LiveStreamScreen>(label, false, 0xF59E0B, true);

    {
        std::lock_guard<std::mutex> lock(mu);
        if (state != State::Opening || seq != my_seq) {
            if (state == State::Stopping && seq == my_seq) state = State::Idle;
            return;
        }
        screen = next;
    }

    // LVGL thread only: screen_manager.push calls onEnter synchronously, which
    // sets UiMode::Hidden + BSP_ROTATION_90 before openOverlay/presenter begin.
    screen_manager.push(next);
}

}  // namespace

PlayOutcome requestPlay(const std::string &kind_arg, const std::string &request_id_arg) {
    uint64_t my_seq = 0;
    {
        std::lock_guard<std::mutex> lock(mu);
        if (state != State::Idle) {
            if (state != State::Stopping && !request_id_arg.empty() &&
                request_id_arg == request_id) {
                return { PlayStatus::AlreadyActive,
                         "{\"ok\":true,\"already_active\":true,\"greet\":" +
                             statusObjectJsonLocked() + "}" };
            }
            return { PlayStatus::BusyGreeting,
                     "{\"ok\":false,\"error\":\"greet_busy\",\"greet\":" +
                         statusObjectJsonLocked() + "}" };
        }
        if (live_screen_count.load() > 0) {
            return { PlayStatus::BusyStream,
                     "{\"ok\":false,\"error\":\"live_stream_busy\",\"greet\":" +
                         statusObjectJsonLocked() + "}" };
        }
        seq += 1;
        my_seq = seq;
        kind = kind_arg;
        request_id = request_id_arg;
        reason.clear();
        state = State::Opening;
    }

    const std::string kind_copy = kind_arg;
    lv_lock();
    const lv_result_t res =
        lv_async_call([my_seq, kind_copy] { openOnLvgl(my_seq, kind_copy); });
    lv_unlock();

    if (res != LV_RESULT_OK) {
        std::lock_guard<std::mutex> lock(mu);
        if (seq == my_seq && state == State::Opening) {
            state = State::Idle;
            reason = "schedule_failed";
        }
        return { PlayStatus::Unavailable,
                 "{\"ok\":false,\"error\":\"greet_unavailable\",\"greet\":" +
                     statusObjectJsonLocked() + "}" };
    }

    std::lock_guard<std::mutex> lock(mu);
    return { PlayStatus::Started,
             "{\"ok\":true,\"already_active\":false,\"greet\":" +
                 statusObjectJsonLocked() + "}" };
}

std::string requestStop(const std::string &reason_arg) {
    const std::string why = reason_arg.empty() ? "http_stop" : reason_arg;
    bool stopped = false;
    std::weak_ptr<LiveStreamScreen> target;
    {
        std::lock_guard<std::mutex> lock(mu);
        if (state != State::Idle) {
            stopped = true;
            state = State::Stopping;
            reason = why;
            target = screen;
        }
    }

    if (stopped) {
        // Runs after any already-queued openOnLvgl on the LVGL thread, so a
        // stop racing an open cancels or pops that exact greeting screen.
        lv_lock();
        lv_async_call([target, why] {
            if (auto self = target.lock()) {
                self->scheduleGreetingPop(why);
                return;
            }
            std::lock_guard<std::mutex> lock(mu);
            if (state == State::Stopping) state = State::Idle;
        });
        lv_unlock();
    }

    std::lock_guard<std::mutex> lock(mu);
    return std::string("{\"ok\":true,\"stopped\":") + (stopped ? "true" : "false") +
           ",\"greet\":" + statusObjectJsonLocked() + "}";
}

std::string statusObjectJson() {
    std::lock_guard<std::mutex> lock(mu);
    return statusObjectJsonLocked();
}

std::string statusEnvelopeJson() {
    std::lock_guard<std::mutex> lock(mu);
    return "{\"ok\":true,\"greet\":" + statusObjectJsonLocked() + "}";
}

void liveScreenEntered() {
    live_screen_count.fetch_add(1);
}

void liveScreenExited() {
    live_screen_count.fetch_sub(1);
}

void setStreamListening(bool listening) {
    stream_listening.store(listening);
}

void setGreetingUiMode(int mode) {
    greeting_ui_mode.store(mode);
}

void notifyGreetingEnter() {
    std::lock_guard<std::mutex> lock(mu);
    // A concurrent HTTP stop may have marked Stopping while push was in flight;
    // never flip Stopping back to Opening here.
    if (state != State::Stopping) state = State::Opening;
}

void notifyGreetingPlaying() {
    std::lock_guard<std::mutex> lock(mu);
    if (state == State::Opening) state = State::Playing;
}

void notifyGreetingStopping(const std::string &why) {
    std::lock_guard<std::mutex> lock(mu);
    if (!why.empty()) reason = why;
    if (state != State::Idle) state = State::Stopping;
}

void notifyGreetingExit() {
    std::lock_guard<std::mutex> lock(mu);
    state = State::Idle;
    screen.reset();
}

}  // namespace greet
