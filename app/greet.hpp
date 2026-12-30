/* SPDX-License-Identifier: MIT */

#pragma once

#include <string>

class LiveStreamScreen;

// Remote greeting controller shared by the :5089 HTTP door and LiveStreamScreen.
//
// HTTP entry points (requestPlay / requestStop / statusObjectJson /
// statusEnvelopeJson) never touch LVGL widgets or screen_manager directly:
// screen push/pop is scheduled onto the LVGL thread with lv_async_call.
//
// Lock order is ALWAYS lv_lock -> mu_ (LVGL callbacks hold lv_lock and take mu_
// inside the notify* hooks). HTTP callers therefore release mu_ BEFORE taking
// lv_lock to enqueue work. statusObjectJson/statusEnvelopeJson and
// setStreamListening never take lv_lock, so they are safe inside /stats.

namespace greet {

enum class PlayStatus {
    Started,        // accepted, LVGL push scheduled
    AlreadyActive,  // same non-empty request_id while active -> HTTP 200
    BusyGreeting,   // greeting already active/stopping -> HTTP 409 greet_busy
    BusyStream,     // another LiveStreamScreen is open -> HTTP 409 live_stream_busy
    Unavailable,    // lv_async_call failed -> HTTP 503 greet_unavailable
};

struct PlayOutcome {
    PlayStatus status = PlayStatus::Started;
    std::string body_json;  // full JSON body including "ok" and "greet"
};

// kind must already be validated ("tts" | "expression" | "manual") and
// request_id <= 64 bytes.
PlayOutcome requestPlay(const std::string &kind, const std::string &request_id);

// Idempotent stop. Returns full JSON body {"ok":true,"stopped":...,"greet":...}.
std::string requestStop(const std::string &reason);

// Inner greet JSON object and the /greet/status envelope. Never touch LVGL.
std::string statusObjectJson();
std::string statusEnvelopeJson();

// ---- Hooks called from LiveStreamScreen / stream tasks ----

// All LiveStreamScreen instances (greeting or not), for the non-greeting 409 guard.
void liveScreenEntered();   // LVGL thread, once per onEnter
void liveScreenExited();    // LVGL thread, once per onExit

void setStreamListening(bool listening);  // atomic; any thread (startStream/stopStream)
void setGreetingUiMode(int mode);  // 0=Hidden, 1=Bars, 2=Settings; LVGL thread

void notifyGreetingEnter();                       // LVGL thread, greeting onEnter
void notifyGreetingPlaying();                     // LVGL thread, tick sees Playing
void notifyGreetingStopping(const std::string &reason);  // sets Stopping + reason
void notifyGreetingExit();                        // LVGL thread, after teardown

}  // namespace greet
