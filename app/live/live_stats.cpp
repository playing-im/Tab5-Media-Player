/* SPDX-License-Identifier: MIT */

#include "live_stats.hpp"

namespace live_stats {

Snapshot snapshot() {
    Snapshot snap;
    snap.active = detail::g_active.load(std::memory_order_relaxed);
    snap.width = detail::g_width.load(std::memory_order_relaxed);
    snap.height = detail::g_height.load(std::memory_order_relaxed);
    snap.fps = detail::g_fps.load(std::memory_order_relaxed);
    snap.video_presented = detail::g_video_presented.load(std::memory_order_relaxed);
    snap.video_dropped = detail::g_video_dropped.load(std::memory_order_relaxed);
    snap.video_late = detail::g_video_late.load(std::memory_order_relaxed);
    snap.max_video_late_us = detail::g_max_video_late_us.load(std::memory_order_relaxed);
    snap.audio_presented = detail::g_audio_presented.load(std::memory_order_relaxed);
    snap.audio_dropped = detail::g_audio_dropped.load(std::memory_order_relaxed);
    snap.last_video_pts_us = detail::g_last_video_pts_us.load(std::memory_order_relaxed);
    snap.last_audio_pts_us = detail::g_last_audio_pts_us.load(std::memory_order_relaxed);
    snap.av_drift_us = static_cast<int64_t>(snap.last_audio_pts_us) -
                       static_cast<int64_t>(snap.last_video_pts_us);
    const int64_t anchor = detail::g_anchor_us.load(std::memory_order_relaxed);
    snap.session_elapsed_us = anchor ? now_us() - anchor : 0;
    return snap;
}

}  // namespace live_stats
