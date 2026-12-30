/* SPDX-License-Identifier: MIT */

#pragma once

#include <atomic>
#include <cstdint>

#include "esp_timer.h"

// Session counters for the live T5M1 stream, readable from any task.
//
// The live stream screen feeds these at its presentation and drop points; the
// screen door (GET /stats on port 5089) reads them for long-run measurement
// without reaching into the screen's private state. Every field is an atomic
// because rx, pump and audio run on separate tasks.
namespace live_stats {

struct Snapshot {
    bool active = false;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t fps = 0;
    uint32_t video_presented = 0;
    uint32_t video_dropped = 0;
    uint32_t video_late = 0;
    int64_t max_video_late_us = 0;
    uint32_t audio_presented = 0;
    uint32_t audio_dropped = 0;
    uint64_t last_video_pts_us = 0;
    uint64_t last_audio_pts_us = 0;
    // Last-audio minus last-video presented PTS at snapshot time: positive
    // means the sound runs ahead of the picture. Both sides now come from real
    // output points (audio I2S write in audioLoop; video draw+present in the
    // video_presenter present callback, not pump-queue submit which ran a
    // pipeline depth ahead of glass). Meaningless before both have presented.
    int64_t av_drift_us = 0;
    int64_t session_elapsed_us = 0;
};

// Marks a session start; elapsed time counts from here. Zero geometry is
// filled in by note_geometry() when the first video header arrives.
void reset_session();

// Video geometry as carried by the T5M1 video headers.
void note_geometry(uint32_t width, uint32_t height, uint32_t fps);

// A video frame counted toward presented stats. LiveStreamScreen calls this
// from the video_presenter present callback (after draw + present), passing the
// stream pts_us of the presented frame and late_us = lateness beyond its
// on-time tolerance (0 when within tolerance). Keep threshold simple (> 0 is
// late) so existing host unit tests of the registry stay valid unchanged.
void note_video_presented(uint64_t pts_us, int64_t late_us);
void note_video_dropped();

// A PCM packet actually written to the audio output.
void note_audio_presented(uint64_t pts_us);
void note_audio_dropped();

// Session torn down (back to the shelf, stream stopped). Counters stay
// readable for the report until the next reset_session().
void end_session();

// Assembles the counters into one relaxed-load snapshot. drift is last audio
// PTS minus last video PTS; session_elapsed_us runs from reset_session().
Snapshot snapshot();

// Inline feeders — the atomics live here so the hot paths stay in the header
// and the .cpp only carries the snapshot assembly.
// Microseconds on the device's monotonic clock (esp_timer on target, the
// idf_compat shim on the simulator).
inline int64_t now_us() { return esp_timer_get_time(); }

namespace detail {

inline std::atomic<bool> g_active{ false };
inline std::atomic<uint32_t> g_width{ 0 };
inline std::atomic<uint32_t> g_height{ 0 };
inline std::atomic<uint32_t> g_fps{ 0 };
inline std::atomic<uint32_t> g_video_presented{ 0 };
inline std::atomic<uint32_t> g_video_dropped{ 0 };
inline std::atomic<uint32_t> g_video_late{ 0 };
inline std::atomic<int64_t> g_max_video_late_us{ 0 };
inline std::atomic<uint32_t> g_audio_presented{ 0 };
inline std::atomic<uint32_t> g_audio_dropped{ 0 };
inline std::atomic<uint64_t> g_last_video_pts_us{ 0 };
inline std::atomic<uint64_t> g_last_audio_pts_us{ 0 };
inline std::atomic<int64_t> g_anchor_us{ 0 };

}  // namespace detail

inline void reset_session() {
    detail::g_width.store(0, std::memory_order_relaxed);
    detail::g_height.store(0, std::memory_order_relaxed);
    detail::g_fps.store(0, std::memory_order_relaxed);
    detail::g_video_presented.store(0, std::memory_order_relaxed);
    detail::g_video_dropped.store(0, std::memory_order_relaxed);
    detail::g_video_late.store(0, std::memory_order_relaxed);
    detail::g_max_video_late_us.store(0, std::memory_order_relaxed);
    detail::g_audio_presented.store(0, std::memory_order_relaxed);
    detail::g_audio_dropped.store(0, std::memory_order_relaxed);
    detail::g_last_video_pts_us.store(0, std::memory_order_relaxed);
    detail::g_last_audio_pts_us.store(0, std::memory_order_relaxed);
    detail::g_anchor_us.store(now_us(), std::memory_order_relaxed);
    detail::g_active.store(true, std::memory_order_relaxed);
}

inline void note_geometry(uint32_t width, uint32_t height, uint32_t fps) {
    detail::g_width.store(width, std::memory_order_relaxed);
    detail::g_height.store(height, std::memory_order_relaxed);
    detail::g_fps.store(fps, std::memory_order_relaxed);
}

inline void note_video_presented(const uint64_t pts_us, const int64_t late_us) {
    detail::g_video_presented.fetch_add(1, std::memory_order_relaxed);
    detail::g_last_video_pts_us.store(pts_us, std::memory_order_relaxed);
    if (late_us > 0) {
        detail::g_video_late.fetch_add(1, std::memory_order_relaxed);
        int64_t prev = detail::g_max_video_late_us.load(std::memory_order_relaxed);
        while (late_us > prev &&
               !detail::g_max_video_late_us.compare_exchange_weak(prev, late_us,
                                                                  std::memory_order_relaxed)) {
        }
    }
}

inline void note_video_dropped() {
    detail::g_video_dropped.fetch_add(1, std::memory_order_relaxed);
}

inline void note_audio_presented(const uint64_t pts_us) {
    detail::g_audio_presented.fetch_add(1, std::memory_order_relaxed);
    detail::g_last_audio_pts_us.store(pts_us, std::memory_order_relaxed);
}

inline void note_audio_dropped() {
    detail::g_audio_dropped.fetch_add(1, std::memory_order_relaxed);
}

inline void end_session() { detail::g_active.store(false, std::memory_order_relaxed); }

}  // namespace live_stats
