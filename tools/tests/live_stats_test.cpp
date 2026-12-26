/* SPDX-License-Identifier: MIT */

// Host test for the live_stats registry: counters, drift math and the
// snapshot assembly the /stats door reports. Run from tools/tests/run.sh.

#include "live/live_stats.hpp"

#include <cassert>
#include <cstdio>

using namespace live_stats;

static void test_session_and_counters() {
    reset_session();
    note_geometry(1280, 720, 30);

    note_video_presented(1000, 0);
    note_video_presented(2000, 500);
    note_video_presented(3000, -200);  // early, not late
    note_video_dropped();
    note_audio_presented(2400);
    note_audio_dropped();
    note_audio_dropped();

    const Snapshot snap = snapshot();
    assert(snap.active);
    assert(snap.width == 1280 && snap.height == 720 && snap.fps == 30);
    assert(snap.video_presented == 3);
    assert(snap.video_dropped == 1);
    assert(snap.video_late == 1);          // only the +500 us one counts
    assert(snap.max_video_late_us == 500);
    assert(snap.audio_presented == 1);
    assert(snap.audio_dropped == 2);
    assert(snap.last_video_pts_us == 3000);
    assert(snap.last_audio_pts_us == 2400);
    assert(snap.av_drift_us == 2400 - 3000);
    assert(snap.session_elapsed_us >= 0);
    std::printf("ok counters\n");
}

static void test_end_and_restart() {
    reset_session();
    note_video_presented(10, 0);
    end_session();
    assert(!snapshot().active);
    // The report window keeps the counters until the next session starts.
    assert(snapshot().video_presented == 1);
    // A new session wipes them.
    reset_session();
    assert(snapshot().video_presented == 0);
    assert(snapshot().last_video_pts_us == 0);
    assert(snapshot().av_drift_us == 0);
    assert(snapshot().session_elapsed_us >= 0);
    std::printf("ok end/restart\n");
}

static void test_drift_direction() {
    reset_session();
    note_video_presented(60000000, 0);  // one minute in
    note_audio_presented(60005000);
    // Audio ahead of video reads positive.
    assert(snapshot().av_drift_us == 5000);
    // The picture catching up pulls the drift back toward zero.
    note_video_presented(60004000, 0);
    assert(snapshot().av_drift_us == 1000);
    std::printf("ok drift direction\n");
}

int main() {
    test_session_and_counters();
    test_end_and_restart();
    test_drift_direction();
    std::printf("live_stats tests passed\n");
    return 0;
}
