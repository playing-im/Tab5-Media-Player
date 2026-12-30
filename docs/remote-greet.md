# Remote greeting open (`/greet/*` on :5089)

Remote open lets a station-allowlisted host push a `LiveStreamScreen` in a
landscape `Hidden` (zero-inset) greeting session without anyone touching Tab5,
and returns to the **exact prior `ScreenManager` stack entry** when it ends.

Routes and JSON schemas are shared with the host script
`thinking/mcp/stackchan/tab5/scripts/greet_play.py`; see
`thinking/mcp/stackchan/tab5/docs/greet-remote-open.md` for the full contract.

## Why it is built this way

- **Must run inside `LiveStreamScreen`, not on top of the shelf.** MJPEG's strip
  buffers are the two halves of the 240 KiB internal-SRAM `SharedSram`, which is
  also the main LVGL UI draw buffer. `media_player_acquire_sram()` hides the main
  display and waits for in-flight draws; `onExit` releases it again after
  tearing down the presenter and closing the stream.
- **HTTP task never calls `screen_manager` or LVGL widgets.** `:5089` is served
  by the single `screen_stream` listener task. `app/greet.cpp` owns a small
  mutex-guarded session state (`idle` / `opening` / `playing` / `stopping`) plus
  atomics for `screen_listening`, `live_screen_count` and `greeting_ui_mode`.
  `POST /greet/play` flips state to `opening` and enqueues `openOnLvgl` with
  `lv_async_call` (under `lv_lock`, never holding the `greet` mutex — lock order
  is always `lv_lock` → `mu_`). `openOnLvgl` runs on the LVGL thread and calls
  `screen_manager.push(...)`.
- **First frame is landscape, zero insets.** Tab5's panel is physically
  720×1280 and its main UI is locked to `BSP_ROTATION_90` (`app_entry`). Setting
  `mode_ = UiMode::Hidden` and `rotation_ = BSP_ROTATION_90` in `onEnter` before
  `openOverlay()` and `video_presenter_begin()` means bars are built hidden and
  insets are 0 from the very first pass. While greeting is active,
  `requestMode` ignores mode changes, `setMode` rejects anything other than
  `Hidden`, `refresh()` never auto-switches `Hidden` → `Bars` when not Playing,
  and `rotate()` pins rotation to `BSP_ROTATION_90` (so IMU orientation events
  never turn a 720p greeting sideways). Global orientation settings and NVS are
  not modified; on `onExit`, `ui_orientation_set_listener(nullptr, nullptr)`
  restores the main display to `ui_orientation_current()` as usual.
- **Exact prior screen via `push`/`pop`, never `load`/`top`.** `ScreenManager`
  keeps the leaving `Screen` instance on its stack; `pop()` re-activates that
  same instance and its `root_` (shelf scroll/collection state is not rebuilt
  from scratch). Greeting never calls `screen_manager.load()` or `top()`.
- **Double-pop / UAF guard.** Every greeting exit path (`SessionEnd` hold,
  stream error, 15 s non-playing timeout, `/greet/stop`, touch, failed `onEnter`)
  goes through `scheduleGreetingPop(reason)`, which sets a `pop_scheduled_`
  guard and posts an `lv_async_call` holding only `std::weak_ptr` to the screen.
  That lambda pops only if `!self->exited()` AND
  `screen_manager.current_screen() == self.get()`. `exited_` is set by
  `ScreenManager` before `onExit()` on `pop`/`top`/`load`, so if a voice action
  or external `pop()` already removed the greeting, a pending greeting lambda
  becomes a no-op and can never pop a newly opened screen.
- **Pop is deferred off the click/timer stack.** Touch during greeting calls
  `scheduleGreetingPop("touch")` rather than popping synchronously inside
  `LV_EVENT_CLICKED`, so `onExit()` → `closeOverlay()` never deletes the `ui_`
  display widget tree while LVGL is dispatching an event on it.

## Touch and preemption semantics

- Any tap on the greeting overlay (`ui_` full-screen `video` container — loader
  and labels above it are non-clickable, bars are hidden) exits locally via the
  same teardown as `/greet/stop` (`reason: "touch"`). Greeting tap never pauses
  and never reveals Bars.
- Non-greeting `LiveStreamScreen` open on device: `POST /greet/play` gets
  **409 `live_stream_busy`** (two `LiveStreamScreen` instances would also alias
  the fixed `player_arena()` slot offsets, so they must never stack).
- Voice navigation on Tab5 (`voice_actions` `dispatch_ui`) already calls
  `screen_manager.top()` or `screen_manager.pop()` inside `lv_async_call`:
  `voicecmd exit` pops greeting to its prior screen; navigation actions pop
  greeting down to root and then push/open the target screen with greeting's
  `onExit()` cleanup having already released SRAM, presenter and `:5088`.

## `live_stats` presentation-point accounting (Task 5 PCM fix follow-up)

Previously `LiveStreamScreen::pumpLoop` called `live_stats::note_video_presented`
at `video_presenter_submit` queue-submit time. With pipelined MJPEG that runs a
pipeline depth (~4–4.5 frames, ~300 ms at 15 fps) ahead of the frame actually
drawn on glass, and it also counted frames that `video_presenter` later dropped
before draw — so `/stats` `av_drift_us` (`last_audio_pts - last_video_pts`)
compared audio's I2S-write PTS against a queue-upstream video PTS (a constant
~-304 ms offset in simulator even when on-glass audio and video were both on
`due_us`).

`video_presenter` now carries optional `pts_us` through `Job`/`Ready` (new
trailing default `pts_us = UINT64_MAX` parameter on `video_presenter_submit`, so
all existing callers compile unchanged) and exposes
`video_presenter_set_present_cb(cb, user)`. The callback fires on the presenter
worker thread right after `show_frame` draws and calls `present()` (never for
repaints or pre-draw drops, and only when `pts_us != UINT64_MAX`). Greeting or
normal `LiveStreamScreen` installs it in `onEnter` and clears it at the top of
`onExit`, and `onPresenterFramePresented` feeds `live_stats::note_video_presented`
from that real present point (counting `video_late` only for lateness beyond a
20 ms on-time window so draw-cost jitter around smoothed `s_draw_us` is not
flagged as late). `live_stats.hpp` registry functions, `av_drift_us` formula and
`live_stats_test.cpp` are unchanged; `/stats` field names and JSON shape are
unchanged (`measure_run.py` keeps working and now measures true presented fps
and true presented-vs-audio drift). `Clock` anchoring is also unchanged: once
host start gate emits audio `pts=0` and video `pts=0` together, whichever lands
first anchors `Clock` with `first_pts_us = 0` and both tracks share one
`due_us(pts)` schedule (anchoring at `SessionStart` would instead be exposed to
variable host prebuffer/connect latency before the first media packet).

## Simulator verification

```sh
nix develop -c python3 simulator/verify_greet_remote.py
```

Covers 405/400/413/403/409, 2048-byte boundary, idempotent `request_id`,
Hidden `ui_mode` past 4 s loader, first-frame landscape pixel geometry via
`/screen.jpg` (corner colour markers + centre square size), SessionEnd restore
(`mean_diff=0` in sim), non-shelf prior screen restore, `/greet/stop`, touch
interrupts, voice preemption and post-preemption reopen, open timeout,
bad-header error restore, PCM audio counters and `greet_play.py` end-to-end.
