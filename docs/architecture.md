# Architecture

## Layout

| path | what it is |
|---|---|
| `app/` | the firmware, shared verbatim by both targets (device + host simulator) |
| `components/` | project-specific components (`vdec_common`, `h264_dec`, `mpeg2_dec` in plain C; `airplay` in C++) |
| `esp32p4/` | ESP-IDF wrapper for the Tab5: sdkconfig, partition table, `app_main` |
| `esp32p4oc/` | the same wrapper overclocked (CPU 400 MHz, PSRAM 220 MHz); see [Overclocked build](#overclocked-build) |
| `simulator/` | host wrapper: SDL/host `main`, its own sdkconfig |
| `simulator/verify/` | harness scripts for headless UI checks |
| `esp-devkit/` | submodule: BSP, LVGL port, `ui_framework`, `media_framework` (read-ahead buffer, tags, demuxers), harness, resgen (see [`resources.md`](resources.md)) |
| `tools/converter-rs/` | host CLI, desktop app and browser version that convert videos for the player (see [`converter.md`](converter.md)) |

Everything shared lives in esp-devkit and is consumed through `devkit.cmake`
(`devkit_idf_init` / `devkit_simulator`). Reusable board/simulator/UI
infrastructure is advanced in esp-devkit first, then this repo bumps the
submodule pointer. Project-specific components go under a top-level
`components/`, which both wrappers list in `COMPONENT_DIRS`.

`app/CMakeLists.txt` globs its sources with `CONFIGURE_DEPENDS`: the
simulator's Ninja build otherwise never re-scans the tree, and a newly added
`.cpp` fails at link time until someone reconfigures by hand (`idf.py` always
reconfigures, so the device build hides this). The flag is dropped under
`CMAKE_SCRIPT_MODE_FILE` because ESP-IDF's requirement scan includes component
CMakeLists in script mode, where it is a hard error.

`app_entry()` in `app/media_player.cpp` is the single entry point for both
targets: `bsp_init()`, the esp-devkit LVGL port, `display_manager.create_display()`,
then the first screen. `esp32p4/main/main.cpp` and `simulator/main/main.cpp` only
call it.

The media pipeline (containers, decode, presentation, audio, and the extension
points left for MKV/H.264/playlists) is described in [`playback.md`](playback.md).
The image viewer, which shares the decoders but none of the playback machinery,
is described in [`images.md`](images.md).

## Shared SRAM buffer

`app/media_player.cpp` reserves one 245760-byte, 64-byte-aligned array in
`.bss`, which lands in internal SRAM (`CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY`
is off). It is split into two halves that serve two owners in turn:

- the main LVGL display renders in `DisplayRenderMode::Partial` with the halves
  as its two draw buffers;
- MJPEG playback uses them as `jpeg_decode_enhanced` strip buffers;
- H.264 and MPEG-2 playback use the whole block as the decoder's work arena
  (`SharedSram::base`/`bytes`, see [`h264.md`](h264.md#memory) and
  [`mpeg2.md`](mpeg2.md#memory)).

A hidden display does not render, so the halves are free while the main display
is hidden. `media_player_acquire_sram()` hides it and waits for
`bsp_display_wait_draw()`, because the second buffer makes partial blits
asynchronous and one may still be reading a half. `media_player_release_sram()`
shows it again. Anything else that wants the halves goes through the same pair,
which also means media that keeps the LVGL main UI on screen cannot use them.

The size is two strips of 16 rows × 2560 px × 3 bytes, which is where the 2560 px
width limit for MJPEG comes from. The same 240 KiB is also what caps H.264 at
1280 px wide.

Tasks that run PIE code get their stacks from `MALLOC_CAP_SIMD` alone
(`video_create_task()`): this build lets the heap use RTC RAM, and a PIE task
whose stack lands there hangs the chip when FreeRTOS saves its vector
registers. Adding `MALLOC_CAP_INTERNAL` looks harmless but leaves almost no
matching memory by the time the player opens (details in
[`h264.md`](h264.md#pie)). If `video_presenter_begin()` fails anyway,
`VideoPlayerScreen` gives the SRAM back and says so in a modal.

The video decoders are no longer the only PIE code: image_framework decodes
JPEG and resizes with it too, which puts the same rule on the metadata worker's
decoder task and on the buffers it hands the decoder
([`metadata.md`](metadata.md#nothing-of-this-lives-in-internal-ram)).

## Media arena

`app_entry()` also allocates the 4 MB PSRAM arena that playback reads into
(see [`playback.md`](playback.md)). It is allocated at boot and never freed
because it must be one contiguous block: allocating it per session would risk
PSRAM fragmentation making it unavailable after the UI has been used for a
while. It cannot be a `.bss` array like the SRAM buffer, because `.bss` stays in
internal RAM.

The Video Input screen borrows the same arena for camera frames while it is
open (see [Video input](#video-input)); `player_arena()` hands it out between
`player_close()` and the next `player_open()`.

A second, 512 KB arena is allocated next to it for the metadata worker, which
opens files for their tags and cover art while the player holds the big one
(see [`metadata.md`](metadata.md)).

## Audio decoder memory

`CONFIG_ESP_SYSTEM_ALLOW_RTC_FAST_MEM_AS_HEAP=n` keeps the P4's 32 KiB LP/RTC
SRAM out of the heap. It is reachable from the HP core but uncached and behind
the LP bus, so it is far slower than PSRAM, which is cached: once internal SRAM
ran short, an MP3 decoder's ~25 KiB of working buffers landed there and
decoding one frame went from 3 ms to 37 ms — 26 cycles per instruction, below
real time, which dragged the whole timeline down because the media clock
follows the audio position. Anything that quietly lands in that pool has the
same failure mode, so the pool is gone rather than steered around.

The `media_audio` task therefore takes a 4 KiB stack for every codec: ADPCM
uses under 1 KiB, AAC (`audf_aac`) under 2 KiB including a bench task's own
frames, MP3/MP2 (`audf_mp3`) under 2 KiB and Opus (`audf_opus`) under
2.7 KiB.

Decoded PCM goes out through a second task, `audio_output` (4 KiB, kept once
created), with two 64 KB PSRAM buffers handed back and forth: the decoder fills
one while the other is written. IDF's `i2s_channel_write()` keeps its last DMA
buffer half filled for the next call, and drops it for a fresh one when that
call comes after four of the six 240-frame buffers have played (~22 ms at
44.1 kHz); the half-filled rest then plays as zeros, a click that
`on_send_q_ovf` never reports. Decoding a 4096-frame FLAC/ALAC packet between
two writes was enough to get there. A FIFO would cost a copy through PSRAM and
a bigger I2S ring internal SRAM, so neither is used.

## Hygge shelf

`HyggeShelfScreen` is the boot screen of the adult handheld. It fetches the
host station manifest (`192.168.31.242:5090/manifest?member=<slug>`) in a
worker task, retries while Wi-Fi is coming up, and renders three tabs in the
order Videos,
Local (local network library; marked with the Infuse icon since Emby/Plex
rows will share this tab), Stories. There is no title/count header;
the compact toolbar has icon tabs with count badges in Haji amber, a
full-width centre layer carrying page arrows (`1/5`) or status text so it is
truly centred on screen, then Settings, Theme and the Haji avatar at the far
right: all three sit in identical 56px circles on the same card colour, with
the Settings/Theme icons in the palette text colour and the avatar image
inside the circle. Tapping the avatar toggles the active member profile
(`hygge` ↔ `benben`): the avatar swaps between the Haji and Benben light/dark
resources, the manifest reloads through the Watching.im loader, the collection
stack clears and the first non-empty tab is selected (Benben opens his own
Videos tab; his 10-series Local shelf is one tab away under the Infuse icon). While loading, a
full-screen `WatchingLoader` shows the Watching.im aperture animation
(24 pre-rendered 120x120 frames under `app/resources/images/watching-mark-*.png`,
played by `lv_animimg`), the "I'm Watching" brand line, a caption and an
amber progress bar that fills left-to-right (capped while waiting) and
completes to 100% before the shelf appears; it is destroyed when the shelf is
ready so harness idle detection stays animation-free.

A health timer polls `GET /health` in a short worker task every 2 s while the
shelf is active. The probe connects with a 2 s deadline (a blocking `connect()`
to an unreachable host would retry for tens of seconds and pin the probe's
task, and the shelf would then pile up blocked probes), and only **two
consecutive** failures count as the station being down - one missed probe can
be a busy host or a Wi-Fi hiccup. An unreachable station (`/health` must
answer HTTP 200 with `ok: true` within 2 s, twice in a row) sets a persistent
amber bubble immediately left of the avatar reading `Station unavailable at
192.168.31.242:5090` (the address it tried, so a changed host IP is visible);
on startup the
loader is hidden instead of spinning forever, and the shelf content stays
visible if it was already loaded. The bubble has no 7 s auto-hide while the
station is down, and the next healthy probe clears it (calling `start_loading`
if the shelf never loaded). Transient errors from play/list keep their 7 s
bubble behaviour. The Settings button pushes
the upstream Home screen in embedded mode (Wi-Fi/display/sound), with the
top-left back button returning to the shelf. The Theme button toggles a
persisted light/dark palette (`settings_shelf_dark`), using `hygge-bg.png` in
light mode and the transparent `hygge.png` version in dark mode for the avatar.

Videos and Local use a two-column, five-row page (10 items) with 160x90
thumbnails; partial pages split the items evenly across the two columns.
Stories use a five-column page of vertical cards with 220x330 posters
(`cover-vertical.jpg` when present) and 5 stories per page. Posters are
fetched from `/poster?id=&w=&h=`. Empty poster failures simply leave the
text row/card. Collection rows (`kind: "playlist"`, `"series"`, `"season"`)
carry an amber badge on the thumbnail: playlists show the playlist icon with
`item_count`, while series and seasons show the TV icon alone (their season /
episode numbers are in the subtitle). Series
cards show `N seasons · M episodes`, season cards show episode counts, and
episode rows show their `SxxExx` code. Opening an episode passes
`<series> · <SxxExx> · <episode name>` as the player top-bar title. Tapping a collection pushes a frame on
an in-place collection stack (fetched from `/playlist?id=...`) with a back
button + title replacing the tabs; back pops one level, so Benben's Infuse
library navigates series → season → episode while YouTube playlists keep the
same one-level sub-list behavior. Only leaf rows call `/play`.

Selecting anywhere on a row POSTs its opaque id and the device's Wi-Fi IP to
`/play`, then pushes `LiveStreamScreen` to receive the host's stream. While
the device listens and waits for the first packet, `LiveStreamScreen` shows
the same `WatchingLoader` animation (no "Listening on..." / "Waiting for
video" text); on the first playing packet the bar completes left-to-right and
then hides, while errors/end hide it immediately without a completion flash. The station answers 202 immediately and resolves
in a worker: stories skip the spoken-intro `v00` and start at `p01 + v01`, then
send each following page image at the next narration page's PTS. Videos
resolve through yt-dlp with `--remote-components ejs:github` and optional
browser cookies, and ffmpeg gets `-http_proxy` from the host environment for
remote URLs. Videos default to a 1024x576 output at source fps (exact 16:9 and
the panel's 1.25x integer scale step, filling 1280x720); a 720p mode remains
available. A resolution or connection failure is sent back as a `T5M1`
SessionError whose text the device shows on screen; the device never sees
provider URLs or filesystem paths.

The top bar shows the video title passed from the shelf (or "Live Stream"
when opened from Settings). The bottom bar shows elapsed media PTS,
resolution and measured presentation fps (1-second window); drop counters
stay internal/log-only rather than on screen. PCM uses 20 ms packets; the stream clock adds a 400 ms
start delay and 600 ms queue bounds to absorb proxy jitter. Video keeps eight
512 KiB PSRAM slots (same 4 MB arena) to absorb startup decode jitter, and the
audio task is pinned to core 1 above LVGL so the core-0 video presenter cannot
starve it during MJPEG decode. A normal stream end shows "Playback finished"
before returning to the shelf automatically. The upstream Media Player
settings screens remain in the tree for maintenance but are no longer the
startup surface.

The font chain uses the combined NotoSansCJK subset (see
[`fonts.md`](fonts.md)) so Traditional/Simplified Chinese Hygge titles and
Japanese file names render without placeholder boxes.

## Worker tasks and memory hygiene

Every screen that starts short-lived worker tasks (shelf load/health/quote
prefetch, planner/clock/music/quote fetches, music control, camera snapshot)
must run the task body inside a `run` lambda/scope before calling
`vTaskDelete()`: FreeRTOS task self-deletion does not unwind C++, so local
`std::string`/`std::weak_ptr`/`std::shared_ptr` destructors would otherwise be
skipped and leak internal RAM (see [`memory.md`](memory.md)). The soak test in
`tools/memleak_check.py` drives the screen cycles through the harness `mem`
command and fails on heap drift; use it before a firmware delivery.

## Idle screen-off eco mode

`app/eco_screen.{hpp,cpp}` is a display-only state machine
`Awake → ScreenOff → WakeFade → Awake`. After the persisted `screentimeout`
setting (default 1800 s; Display page: Off / 10 / 20 / 30 / 60 / 120 min) the
backlight goes straight to 0 — there is no Dim stage. LVGL inactivity is the
idle clock, and `eco_screen::activity()` resets it for programmatic changes.
Wake restores the saved brightness over 300 ms.

**Screen-off is night-only (after 21:00 local time, Shanghai).** `tick()` asks
`app/eco_night.hpp` before letting the timeout fire: before 21:00 an idle panel
stays lit and the suppression is logged once (`screen off suppressed before
21:00`). If the clock is not valid yet (the station never supplied the time),
the previous behavior is kept so an un-networked panel still sleeps on idle
instead of staying lit forever. `tools/tests/eco_night_test.cpp` covers the
gate (noon/20:xx suppressed, 21:xx allowed, unknown clock allowed).

The wake overlay lives on the active LVGL display's top layer, not the default
display: during a Live Stream the main shelf is hidden and the stream overlay
is a separate display. The overlay consumes the waking contact until release
with `lv_indev_wait_release`, so the first tap does not activate a shelf card.
`LiveStreamScreen` reports whether the stream is video; active video holds the
screen awake, while audio stories may enter ScreenOff and keep playing. The
story UI timer pauses while the panel is off and repaints on wake. Eco state is
never persisted; boot starts Awake and a restored brightness still applies.

## Orientation

`app/ui_orientation.cpp` follows `bsp_imu_get_orientation()` for all four
rotations; `UNKNOWN` and `FACE_UP/DOWN` keep the current one. The Hygge
handheld fork boots locked to `BSP_ROTATION_90` (1280x720 landscape) because a
flat-held screen otherwise retains the upstream portrait default; the Display
settings can still unlock rotation if needed. With no listener
it rotates the main display with `display_manager.set_rotation`, which the
Partial render mode supports and which swaps the LVGL resolution. Home has its
own landscape layout (see [Home screen](#home-screen)); the video player handles
rotation itself. `AudioPlayerScreen` keeps the main display, so it is rotated
for it and only relays out its own contents on `LV_EVENT_SIZE_CHANGED`, like
Home.

While the video player is open it registers itself as the listener and the main
display is left alone. `set_rotation` re-hands the draw buffers to LVGL, and
during playback those buffers are the decoder's. The main display catches up
when the listener is cleared, which `VideoPlayerScreen::onExit` does after the
decoder is gone and before the display is shown again.

Opening the player keeps whatever rotation the UI already has; the video's
aspect does not choose it.

Rotation Lock (Home > Display) freezes the UI at the rotation in effect when it
is switched on, and stops the IMU polling with
`bsp_imu_set_orientation_enabled(false)` for as long as it holds; that is the
only thing the lock buys over ignoring the callback. `settings.cpp` owns the
state and `settings_set_rotation_lock` is the single entry point, so a second
place to toggle it only has to call that; `ui_orientation` keeps a copy to drop
callbacks that are already in flight when tracking stops. One NVS byte carries
the rotation and a lock bit. Unlocked, a rotation is written only after the UI
has held it for 5 s, so turning the tablet around does not write NVS on every
step. The saved rotation is applied in `ui_orientation_start` before Home is
created, so a boot lays Home out once instead of rotating it afterwards; if the
IMU then reports a different pose, that pose wins.

## Player overlay

The bars and the two panels (Settings and Media Info) are LVGL objects on one
full-screen display of its own, created when the player opens. It cannot be the
main display: during playback the main display's draw buffers are the SRAM the
decoder took (see [Shared SRAM buffer](#shared-sram-buffer)), so LVGL has
nowhere to render.
`buffer.lines` is kept small because only the bars are ever invalidated; the
default of a quarter screen would be idle PSRAM.

Video and UI share framebuffer 0 — with UI insets set the presenter stops
rotating through the three framebuffers and clips itself out of the UI area,
and LVGL blits the bars into that same buffer. Every pixel belongs to exactly
one of the two, which holds as long as LVGL never invalidates the video area:

- LVGL joins two dirty areas only where they overlap, so the top and the bottom
  bar cannot merge into a full-screen repaint.
- The full-screen object that catches taps on the video carries no styles, so
  pressing it changes no style state and invalidates nothing.
- Anything that invalidates the whole screen paints black over the video. The
  display is created before `video_presenter_begin()` and `onEnter` pushes that
  first pass out with `lv_refr_now` before `player_open`, so it cannot land on
  top of a frame: the board is slow enough to show the frame first, blank it
  and only then play. The only such event left during playback is the
  resolution change inside `set_rotation`, which
  `VideoPlayerScreen::rotate` suppresses with `lv_display_enable_invalidation` and
  replaces with an invalidate of the bars alone.
- Building a bar invalidates wherever it sits until the layout runs, which for
  an aligned bar is the top-left corner, so `buildUi` settles the layout while
  those invalidations are still being dropped. Without that the video is left
  with a black band the size of a bar, visible until the next frame overwrites
  it — which, paused, never comes.

Switching between the bars, a panel and nothing at all is then plain LVGL plus
a clip change, in this order: hide what is leaving, `lv_refr_now` and
`bsp_display_wait_draw` so it is painted out, move the insets, and only then
show what is arriving. Either half in the other order lets the video draw over
the UI, or leaves the UI's last pixels sitting in the video area.

The Settings panel holds the settings that can be changed mid-playback: Color
Mode is not one of them, because reconfiguring the panel format tears the video
path down. It takes a mask of the sections to build, which is how the image
viewer shows the same Display rows without the Sound ones
(see [`images.md`](images.md)); the panel shell and the info rows it shares with
the video player live in `app/screens/player_panel.*`. Bars and panels are never up at the same time, so the volume they
both show is read again when one of them is shown rather than kept in sync.

Media Info takes the same area as Settings, so both are one case in the inset
logic. Its rows come from a `MediaSummary` the player freezes when the file
opens, and which rows exist at all depends on the file, so it is rebuilt every
time it is shown instead of being refreshed in place. It is also the only part
of the overlay that scrolls: three sections do not fit the panel on either
orientation.

The contents are taller than the panel (828 px against 560 in portrait, 640 in
landscape), and repainting that much text per scroll step is beyond what the
board can do into a PSRAM draw buffer. So they are rendered once, on a
throwaway offscreen display, into an RGB565 image in PSRAM (around 1.2 MB,
freed with the image object), and the scroll moves that image: every frame
after the first is a copy instead of fills, rounded rects and glyph blending.
Nothing in the panel changes while it is open, so one render is enough. If the
allocation fails the widgets are simply left in place.

Even cached, the panel and the video are both busy at once on the board and
neither keeps up: the scroll crawls and playback stalls. Suspending only the
decoding while the scroll runs was not enough — the reader and the audio keep
the memory bus busy, and the picture still broke up. So the panel plays over a
stopped picture instead: `setMode()` pauses playback when Media Info opens, and
plays again when it closes, but only if it was playing when the panel opened.
Paused, the player task blocks on its command queue, which leaves the whole
bus to the UI. Pausing before the insets move matters: `handle_repaint()`
ignores a repaint while playing, so it is the pause that lets the still picture
be redrawn into the area the panel leaves it.

## Home screen

`HomeScreen` is one of four ScreenManager screens, next to `VideoPlayerScreen`,
`AudioPlayerScreen` (see [`playback.md`](playback.md#the-audio-screen)) and
`ImageViewerScreen` (see [`images.md`](images.md)). The menu
(SD Card, USB Drive, Display, Sound) and the settings/file browser pages are not
separate screens but a page stack inside it (`app/screens/home/`), because
landscape shows both at once: the menu on the left, the top page on the right.
Portrait shows either the menu (empty stack) or the top page full-screen, which
is the same navigation the separate screens used to give.

The menu pane and the page pane are built once; rotation only resizes and hides
them. Every navigation, rotation and eject rebuilds the page pane on the next
LVGL tick rather than in place. Navigation is triggered from a back button that
the rebuild deletes, and the list calls back into the page that a pop destroys,
so neither can happen inside the event. Pages outlive their views, so rotating
does not re-read anything.

A folder is not a page of its own. `FileBrowser` (`app/screens/file_browser.*`)
keeps the levels from the top of the tree down to the open folder, each with
its listing and scroll offset, and one `FileBrowserPage` wraps it; the back
button asks the page first and pops it only from the top level. The same
browser is what `FilePickerScreen` shows, which has no page stack and has to
open deep in a tree and still go up from there. Going back does not re-read a
directory: a change to the files calls `file_browser_invalidate()`, and every
level listed before it is read again when it is next shown.

The selection mode's operations live in `FileBrowserPage`. Rename and Move are
a `rename()` on the UI thread; Move stays within the storage it started on (its
picker's root is the mount point), so it never has to copy. Names that already
exist at the destination are found before anything moves, and one modal asks
Skip or Keep Both (`name (2).ext`) for all of them; Copy asks the same way.
Delete and Copy run on the task in `app/media/file_operation.*` behind a
progress modal the page polls; its stack is in internal RAM, which is free while
Home is up because the decoders' task stacks are gone. Copy reaches every
storage and measures the bytes before it starts so the bar can follow them.
A second task reads while the operation's task writes, through two 1 MB PSRAM
buffers that exist only while it runs (the decoders' PSRAM is not in use while
Home is up either): between the SD card and a USB drive the two sides overlap,
which took 100 MB from 4.7 to 7.2 MB/s on the board; on one storage they
cannot, and SD to SD stays at 3.5 MB/s, bound by the card's writes. The
buffers are 64-byte aligned so FATFS hands them to DMA instead of bouncing
every sector through internal RAM, which alone took the same copy from 3.2 to
4.7 MB/s. A cancelled or failed copy removes the file it was writing. FATFS is built without file locking, so the page withdraws its
cache requests before deleting rather than letting a reader hold a file that is
being unlinked, and every path it changed is dropped from `media_cache`.

The menu is never rebuilt by navigation, so selecting a row in landscape keeps
its scroll position. `refresh_menu()` rebuilds only the rows, for when the set
of items changes; it keeps the scroll offset and closes the page of a selected
item that went away. The selection is kept as a `MenuId`, not a row index, so
it survives items appearing above it.

Settings pages are pages of that same stack, so a setting opens next to the
menu in landscape like a folder does. `app/settings.cpp` owns the values and
keeps a single NVS handle open for the run, rather than an open/close around
every setting. A setter applies the change to the hardware immediately and only
marks the entry modified; `settings_commit()` writes the marked entries and is
called when an interaction ends: the brightness slider commits on
`LV_EVENT_RELEASED`, not on every `LV_EVENT_VALUE_CHANGED`, so a drag costs one
flash write instead of one per step.

`settings_init()` only opens NVS and reads the values, so `app_entry()` can call
it before `bsp_init()`: the display pixel format is part of `bsp_config` and has
to be known by then. Everything the BSP does not take through `bsp_config` is
pushed by `settings_apply()` right after `bsp_init()`: brightness and the
equalizer. Volume, mute and the headphone callback belong to
`audio_output_init()`, which runs right after it.

The settings pages share their rows, sliders and segmented toggles through
`app/screens/home/settings_widgets.*`; a page is then only its values and the
side effects of changing them.

Volume is stored once per output route — speaker, headphones, and one value
shared by every USB audio device: they are comfortable at very different
settings, so a single value means re-dragging the slider on every insert and
removal. The Sound page shows one slider that follows the route instead.
`app/audio/audio_output.*` owns the route: USB while a device is connected,
otherwise what the BSP's headphone detect reports. `settings.cpp` only stores the
three values. Route changes arrive on the BSP dispatch task and the USB worker
task, so the UI is told through `audio_output_volume_observe()`, whose observers
are dispatched on the LVGL thread and released with the object they were
registered on. `audio_output_set_mute()` is what the player's mute button
toggles — muting by setting the volume to zero would persist the zero. AirPlay's
sender volume goes through `audio_output_apply_volume()`, which is not stored
and lasts until the route changes.

The Display page's Color Mode switches the panel between RGB565 and RGB888
without a restart. `media_player_set_display_pixel_format()` hides the main
display, waits for the blit in flight, calls `bsp_display_reconfigure()` and
rebinds LVGL with `display_manager.set_color_format()`; showing the display
again is what repaints it, because a hidden display drops invalidations. It runs
from `lv_async_call`, not from the click, so the panel is not torn down inside an
LVGL event. The default is RGB565: the panel format is also what the video path
writes into the framebuffers, and 16-bit halves those bytes. A failed switch
leaves the previous format up (the driver restarts the panel with it), so the UI
puts the segment back and says so.

RGB565 needs the PPA fix that `esp-devkit/flake.nix` patches into ESP-IDF: on
v6.1 a rotated SRM blit whose leftover block is smaller than the 2D-DMA FIFO
never raises its completion interrupt, which wedges the whole PPA client. The
landscape UI hits it at 16-bit (a 879x69 chunk) but not at 24-bit (879x46).

Video renderers read the panel format once, when the player opens
(`video_presenter_begin()`), which is fine because Color Mode lives in Home and
the player cannot be open at the same time.

A setting is a `Setting<"key", T, sanitize>` object. Key and sanitizer live in
the type, so the object in RAM is the value plus a modified flag and nothing
else: brightness is two bytes. With the video path short of SRAM, a settings
list that grows to dozens of entries should stay in that order.

`Codec<T>` maps the value type to its `nvs_get_*`/`nvs_set_*` pair, so each
setting is stored at its own width (brightness as `u8`, not `i32`) and a type
the machinery has not seen is one specialization; `std::string` is there
already, because credentials and paths are the obvious next settings. The
sanitizer is the one place a range is written: it clamps both what the UI sets
and what comes back out of NVS, where a value may be stale or garbage.
`for_each_setting` is the list `settings_init` and `settings_commit` walk; a
setting missing from it simply never persists.

Committing untouched entries would not write, but it is not free either: NVS
compares against flash, which costs two 32-byte reads per entry, each with the
cache disabled on both cores. The per-entry modified flag keeps a commit at
zero flash access when nothing changed. Without an NVS partition the settings
still work for the session and only the write is skipped.

On the simulator NVS is esp-devkit's text-file store. Its default is relative
to the process cwd like the SD card redirect, so `run.sh` pins
`SIMULATOR_NVS_PATH` to `simulator/nvs_data.toml`. It outlives the process, so
whatever a verify script changes is still there for the next run; the rotation
lock in particular has to be switched back off at the end, or every later script
starts frozen in that orientation.

Landscape is decided from the Home root's size, not `ui_orientation_current()`:
while the player is open the IMU rotation moves on but the main display does
not, and Home only relayouts when the display actually changes.

A USB disconnect removes every page under `/usb` from the stack, and closes the
player if it is playing from there.

## Overclocked build

`esp32p4oc/` builds the same firmware with the CPU at 400 MHz and PSRAM at
220 MHz from boot; `esp32p4/` stays at the 360/200 MHz Espressif guarantees for
rev 1.x. It shares `main`, `sdkconfig.defaults`, the partition table and
`dependencies.lock` with `esp32p4/` and only adds the two overrides. The gain
did not justify a switch in the UI: H.264 decode got about 6% faster from the
CPU, and PSRAM at 240 MHz took about 3% more off on top of that.

Both clocks need esp-devkit's IDF patches. v6.1 lets Kconfig pick a 400 MHz CPU
on rev 1.x but `rtc_clk.c` rejects it and aborts at boot. `CONFIG_SPIRAM_SPEED_220M`
is the 250 MHz latency settings with MPLL at 440 MHz. At 250 MHz rev 1.x returns
bursts with one byte lane a beat off and stray address bits on writes, and no
DQS phase, delay line, read dummy or drive strength setting changes the rate.
240 MHz runs on some chips and corrupts PSRAM on others, rev 1.3 included;
220 MHz runs on every board at hand. A hash-checked decode is what catches it:
the boot-time memory test and the IDF tuning pattern both pass at 250 MHz.

After an IDF patch changes the IDF store path, an existing `build/bootloader`
CMake cache still points at the old path and the configure step fails; delete
that directory (or `fullclean`). `flake.lock` pins esp-devkit by commit, so a
patch takes effect only after esp-devkit is committed and
`nix flake update esp-devkit` is run.

## CI build

`.github/workflows/firmware.yml` (run by hand or on a `v*` tag) builds
`esp32p4/` and `esp32p4oc/` with esp-devkit's CI actions
(`esp-devkit/docs/ci.md`) and uploads the merged binary for M5Burner, the ELF
and the sdkconfig per target. A tag also publishes a release of that name with
only the two merged binaries attached. The image adds `RESGEN_PYTHON`; its tag
hashes the whole `flake.nix`, so devShell-only edits there rebuild it too. CI
sees only committed state: `sdkconfig` comes from `sdkconfig.defaults`, and
esp-devkit changes need `nix flake update esp-devkit` as for local builds.

## SD card

The card is mounted at `/sdcard` when the Home screen's SD Card button is
pressed, not at boot, so a card inserted after power-on still works and a
missing card surfaces as a modal rather than a log line. It is never unmounted.

`media_directory_list()` classifies entries by `dirent::d_type` rather than `stat`:
on FAT every `stat` is another directory scan, which adds up on a folder of
hundreds of files. Entries starting with `.` are skipped, which also hides the
`._*` AppleDouble files macOS leaves on cards.

The card is mounted with `psram_bounce_buffer`. Reads into a buffer that is not
cache-line aligned (an MP4 index at an arbitrary file offset, for one) go
through a bounce buffer, which IDF otherwise mallocs from internal DMA memory
per read; during playback there is less than a sector of it left, and the read
fails with `allocate_dma_buf: not enough mem`. The P4's SDMMC can DMA into
PSRAM, so the BSP hands it one PSRAM buffer for the whole mount instead.

On the simulator `bsp_sd_mount` redirects `/sdcard` to a host directory
through esp-devkit's `simulator/path_redirect.h`. Its default is relative to the
process cwd, and the harness launches the simulator from wherever `run.sh` was
invoked, so `run.sh` pins `SIMULATOR_SDCARD_PATH` to `simulator/sdcard`
(gitignored — put test media there).

Row labels use the Montserrat fonts, which have no CJK glyphs: non-ASCII file
names render as missing-glyph boxes until a font covering them is loaded.

## USB drive

The USB-A port is driven by esp-devkit's `libs/usb_host`, its own host stack
on IDF's DWC2 HAL rather than `espressif/usb`, with `CONFIG_USBH_MSC`; its
README covers the controller, the transport, why `usb_host_msc` is not used,
and how a mount outlives its drive. It does not use `espressif/usb`: some
capture devices never answer after the second bus reset its enumeration sends,
and its isochronous scheduling stops the channel between transfers. The drive is mounted at `/usb` by the
Home screen's USB Drive button like the SD card. `app_entry()` switches VBUS on
and installs the host stack at boot so a drive plugged in later is seen.

`app_entry()` keeps the first connected `MscDevice` and drops it on its
disconnect. The USB Drive row in the Home menu and in the file picker's storage
list exists only while it is held; both lists are rebuilt from the connect and
disconnect callbacks. Pulling a mounted drive sends `player_eject("/usb")`, which stops
reading at once, then closes a player on a `/usb` file and drops the `/usb`
pages from Home. The mount itself stays until the next
`media_player_mount_usb()`, which runs from Home after the player and the
`/usb` pages are gone and unmounts it before mounting the current drive.

Playback reads borrow `medf_buffer`'s chunks directly, since those are 64 KB
aligned. Measured against `usb_host_msc` on the same drive and file:
sequential 64 KB reads 12.9 -> 16.2 MB/s idle, and during 60 fps 720x1280
playback, where the JPEG decoder and the panel scanout already saturate PSRAM,
a 64 KB chunk takes 10.2 ms instead of 14.4 ms. That holds 50 fps where the
copying path dropped to 36 fps with bursts of 23 dropped frames in a row.

The host stack and its two tasks take about 25 KB of internal RAM at boot.

On the simulator the drive is `SIMULATOR_USBH_MSC_PATH` (`run.sh` pins it to
`simulator/usb`, gitignored), attached at boot when that directory exists.
Harness scripts plug and pull it with `usbh-msc-attach [dir]` /
`usbh-msc-detach`; see `simulator/verify/usb.txt`. Those commands exist only
on the simulator.

## USB audio

A USB audio device on the USB-A port takes the output over while it is
connected (`CONFIG_USBH_UAC`; esp-devkit's `libs/usb_host` README covers what
the driver supports). `app/audio/audio_output.*` is the one output every
player writes to — `audio_decoder` and the AirPlay receiver call
`audio_output_open/write/close`, never `bsp_audio_*` — and it moves an open
stream between the board and the device when one is plugged in or pulled.
Only the first device that connects is used.

The board's DSP, EQ and software gain stay on the board's path: they correct
the built-in speaker and headphone amp, and have nothing to do with an
external DAC. On the device, volume and mute go to its feature unit, and the
slider spans the whole range the device reports, linear in dB from its minimum
at 1 to its maximum at 100, with 0 muting: DACs differ too much in output level
for a fixed dB curve to leave the slider usable on all of them. A device without
a volume control gets a software gain on the board's curve instead (1..100 is
-40..0 dB), and one without a mute control is muted through that gain.

`app/audio/usb_audio_output.*` picks the device format that matches the
stream's channel count with the closest bit depth, and builds an
esp-devkit `audio_framework` graph for whatever differs: channel mixing,
resampling, the software gain, and the sample width at the sink. A stream that
needs none of it goes to the device untouched.

Resampling happens only when the device does not list the stream's rate. The
target is a rate an integer multiple or divisor away when the device has one,
which takes the cheaper `INTEGER` resampler, and otherwise the lowest rate
above the stream's (the highest below it as a last resort). A non-integer
ratio takes `POLYPHASE` for music and AirPlay and Catmull-Rom (`CUBIC`) for
video; `audio_output_open()` carries which of the two a stream is. Everything
the graph allocates comes from PSRAM through the modules' `alloc_caps`. A
stream the graph cannot be built for is logged and consumed in real time as
silence, which keeps the player's clock running.

Hubs are not supported, so a drive, a USB audio device and a camera cannot be
used at the same time.

On the simulator, `usbh-uac-attach [wav] [rate,...]` / `usbh-uac-detach` plug
and pull a device that records to a WAV file; see
`simulator/verify/usb_audio.txt`.

## Video input

A USB camera or capture device (`CONFIG_USBH_UVC`, esp-devkit's
`libs/usb_host` README) adds Video Input to the Home menu's Device section
while it is connected; `app_entry()` keeps the first one, like the drive.
`VideoInputScreen` is pushed full screen like the AirPlay receiver, not as a
Home page, and goes back on its own when the camera is pulled.

It is the video player without the player: the same `video_presenter` and
`MjpegRenderer`, the shared SRAM as strip buffers, the same overlay display and
inset handover (see [Player overlay](#player-overlay) and
[`playback.md`](playback.md#the-overlay)), with frames submitted as they arrive
(`due_us` 0). The bars are 80 px top and bottom, start hidden, and hide again
after 4 s. MJPEG cannot redraw a frame it has drawn, and nothing pins the last
packet the way the player does, so a mode change waits for the next frame to
fill the area the UI left; while a camera sends nothing, that area keeps
whatever was there.

The top bar's right end shows the input format, and opens the Input Format
panel: Resolution and Frame Rate dropdowns over the camera's MJPEG sizes of at
most 1920x1080 pixels that `MjpegRenderer::fits`, at up to 60 Hz (a continuous
interval range is offered as the common rates inside it). The last choice is
one setting, not one per device; a camera without it gets the nearest it
offers, 1280x720 at 30 Hz when nothing was chosen. Switching restarts only the
camera and flushes the presenter: the renderer takes each JPEG at its own size,
so the stream stays open. The panel's Aspect Ratio (also a setting) makes
`video_presenter_set_stretch()` scale each axis to the area on its own; each
axis is still in 1/16 steps, so it fills a 4:3 source but leaves a 16:9 one
where it was. `video_presenter_begin()` turns it off, so the players never
stretch, and only `MjpegRenderer` reads the separate vertical scale.

Frames land in four 1 MB slots carved out of the media arena, which is idle
because the player is closed whenever Home is on screen. Four is what can be out at once: one filling, one
waiting to be received, one in the presenter's queue and one being decoded. A
frame larger than a slot is dropped.

The host stack takes alternates with up to three transactions per microframe,
so a capture dongle that asks for 2048-byte payloads gets its 2 x 1024-byte
alternate rather than a single-transaction one that busy pictures may not fit.

The camera's receive buffers are internal RAM (`libs/usb_host` README, Video):
in PSRAM a quarter of an isochronous camera's packets were lost while the
picture was decoded and shown, which reached the decoder as broken JPEGs, and
a bulk camera's buffers there cost its microphone one packet in twelve. A bulk
camera with 16 KB payloads takes 64 KB of internal RAM while it streams.

If the device also records audio, `CapturePlayback` plays it through
`audio_output` with the Video content type, so the volume slider and the
Settings panel's Sound section are the board's. The device clock and the I2S
clock drift apart, which shows up as the capture ring's fill: it is prefilled
to 20 ms, and while its smoothed fill is more than 3 ms off, each 5 ms chunk
drops or repeats one frame (at most 0.4 %). A read that times out prefills
again.

On the simulator, `run.sh` points `SIMULATOR_USBH_UVC_PATH` at `simulator/uvc`
(gitignored, any 1280x720 JPEGs); see `simulator/verify/video_input.txt` and,
for the Input Format panel, `video_input_format.txt`.

## Live stream

`LiveStreamScreen` listens on TCP 5088 and accepts one host sender. The host is
the client; no Mac address is compiled into the firmware. Its 36-byte header is
`>4sBBHIQIIII`: magic `T5M1`, kind, flags, reserved, sequence, PTS (µs),
payload length, width/sample-rate, height/channels, fps/bits. Kinds are start,
MJPEG, PCM s16le, end and error. A 4 MiB payload cap rejects oversized frames
before reading them.

The RX task drains the socket into four 1 MiB PSRAM video slots and 64 small
PSRAM PCM slots (960 bytes each: 5 ms at 48 kHz stereo). It never presents a
frame directly: `video_presenter_submit` can block and would starve audio. A
separate pump maps source PTS to an absolute `esp_timer` deadline, anchoring on
the first packet (`now + 100 ms + (pts - first_pts)`), and submits through the
opt-in pipelined MJPEG path. File and UVC MJPEG keep their original synchronous
decode path. Video queue age is bounded to 250 ms and audio to 300 ms; a full
queue drops its oldest unheld packet, while presenter-owned slots are never
revoked — their incoming replacement is discarded and counted. Video drops and
audio drops have separate counters because a raw-audio burst otherwise looks
identical to decoder backpressure in the UI.

The audio task writes the same timeline's PCM directly to `audio_output`, not
through `audio_decoder`. It waits for an 8-packet pre-buffer (up to 250 ms)
and the first packet's deadline before opening output, so narration does not
start dry and stutter for the first second; it then relies on
`audio_output_write` backpressure for pacing and sleeps only across a real
gap. Slots are released after write or drop; stop/exit flushes both queues and
the presenter and closes the socket before freeing the PSRAM pool. Raw PCM data
must be writable because `audio_output_write` may filter it in place.

## Wi-Fi

The radio is the C6 coprocessor behind esp-devkit's `libs/wifi` and
`libs/esp_hosted_enhanced`. The SDIO link to it is brought up by
`esp_wifi_init()`, i.e. when Wi-Fi is switched on, not at boot: with Wi-Fi off
the board spends no internal SRAM on it. Switched on, the link's DMA
descriptors and the `hosted_tx`, `hosted_rx` and `wifi_mgr` task stacks come out
of internal SRAM, which is the same pool the video decoders' PIE task stacks
need (see [Shared SRAM buffer](#shared-sram-buffer)).

`wifi::Manager` keeps the credentials in its own `wifi` NVS namespace but not
whether the radio is on, so that is a setting here (`settings_wifi_enabled`).
`settings_apply()` calls `set_enabled(true)` for it, which also rejoins the
saved network; the manager is not touched at all while the setting is off.

The SD card and the SDIO link share the SDMMC controller; the BSP routes the
card's commands through `esp_hosted_enhanced`'s hooks. Wi-Fi stays on during
playback, so its traffic and the card reads contend for the controller.

The RX buffers (`CONFIG_WIFI_RMT_*`) are sized for steady streaming receive
rather than for the least memory.

`WifiPage` registers itself as the manager's listener, which is a single slot;
anything else that wants Wi-Fi state while the page exists has to share it.

On the simulator `libs/wifi` runs its fake backend, driven by the `wifi-aps`,
`wifi-connect-result`, `wifi-delay` and `wifi-drop` harness commands.
`simulator/verify/wifi.txt` expects Wi-Fi off and switches it off again at the
end, because the setting persists in `simulator/nvs_data.toml`.

## Harness

`CONFIG_HARNESS=y` is set for the device build (the simulator always has it),
so `./run.sh simulator --verify` / `./run.sh esp32p4 --verify` can inject touches and read the panel
back as JPEG. The console is USB-Serial-JTAG, which is what keeps full-panel
captures fast. The harness links the JPEG encoder, which is part of why the factory
partition is larger than `singleapp`'s default. Coordinates in scripts are
panel pixels (720x1280 portrait) whatever the UI rotation. Scripts that need
landscape inject it with `imu rot90`; the headless simulator otherwise stays at
rotation 0. See `esp-devkit/docs/harness.md`.

Opening the USB-Serial-JTAG port resets the board, so every
`./run.sh esp32p4 --verify` starts from a fresh boot on the Home screen. A
script cannot pick up where a previous run left off; drive the whole path from
Home in one script.

## Screen stream

`app/screen_stream.{hpp,cpp}` serves the panel over HTTP on port 5089,
started with the display: `GET /screen.jpg` (one JPEG), `GET /screen.mjpeg`
(`multipart/x-mixed-replace; boundary=frame`) and `GET /screen/info`
(`{width,height,readback,port}`). It is the harness `snap` capture path over a
socket — `bsp_harness_display_read` one row at a time under `lv_lock()`, fed
to `imgf_jpege` — so it needs `BSP_DISPLAY_CAP_READBACK` (501 with the reason
otherwise) and the device build's `CONFIG_HARNESS`/`CONFIG_BSP_HARNESS`.

The listener waits for `wifi::manager().status().state` to leave `Off` before
binding: the Wi-Fi backend calls `esp_netif_init()` inside `Manager::bring_up()`
when the radio is switched on (not at boot), and probing esp_netif before that
would post an IPC to a tcpip thread that does not exist yet. Accepted sockets
get 5 s receive and 10 s send timeouts so a silent client cannot hold the
single listener. The capture holds the LVGL lock for the whole frame (the same
lock the harness takes), so the UI pauses for as long as each readback sweep
takes while a client is streaming.

JPEG output and the encoder's block buffer are allocated in PSRAM
(`PsramVector`, `alloc_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT`): a 720×1280
frame at q80 is ~70 KB and the internal heap is what the video decoders need.

`GET /stats` serves the live-stream measurement counters instead of pixels:
the `live_stats` registry (`app/live/live_stats.{hpp,cpp}`, fed by
`LiveStreamScreen` at its presentation and drop points) for presented/dropped
per medium, last video/audio PTS with the audio-ahead-of-video drift and the
late-frame worst case, heap watermarks, per-core CPU idle since the previous
`/stats` poll (FreeRTOS runtime counters, esp_timer clock, U64 counter type —
`CONFIG_FREERTOS_USE_TRACE_FACILITY` + `CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS`
+ `CONFIG_FREERTOS_RUN_TIME_STATS_USING_ESP_TIMER` +
`CONFIG_FREERTOS_RUN_TIME_COUNTER_TYPE_U64` in the sdkconfig) and the SoC
temperature through `esp_driver_tsens`. The simulator answers the same shape
with zero heap and `null` cpu/temp. thinking's `tab5/feed/measure_run.py`
polls it through a long soak and writes the gate report.

The host recorder is thinking's `tab5/feed/screen_record.py` (pulls
`/screen.mjpeg` into ffmpeg; `--still`, `--info`, `--rotate`).

## Shelf persona menu, Benben clock and Hygge quote

The shelf toolbar keeps three top-left entries in the order **Music - Video -
Reading** and one 56×56 square avatar button on the right (same height/top and
bottom alignment as the icons). Music and Video are hierarchical popovers:
Music opens Labs (Listening.im) or Roon (both personas on Tab5), and Video
opens YouTube or Infuse (merging the old separate tabs; the menu shows each
count and the top-level Video badge shows the combined count). The Music badge
shows the current listening.im timetable's track count. Reading opens the
story shelf directly. Tapping the avatar opens the persona popover over the avatar
itself; its header is the persona's avatar image beside their name with a
divider below, then Quote/Clock + Portal (Hygge/Benben), Zone, Theme (sun/moon
icon only), Settings (reuses the embedded `HomeScreen`) and Exit (avatar
chooser, no divider above). The **Choose an Avatar** chooser has a top-right
**Power off** button (power icon plus text); one tap disables the button,
shows `Powering off...`, and calls TAB5's `bsp_power_off()` on the next LVGL
async turn, which quiesces the audio path before asserting the board's
power-off pulse. Under external USB power the board intentionally holds the
rail up and `bsp_power_off()` returns `ESP_FAIL`; the button then re-enables
and shows `Power off failed` so a later battery-powered tap still works.
Adding the icon changes the resources partition, so device updates write both
the app and resources partitions (the standard `idf.py flash` does). **Zone** opens a second popover listing the live
station zones (`GET /music/zones`) with the current zone checked; choosing one
posts its `zone_id` to `POST /music/zone`, which persists on the station only
and updates the selection notice. That row is available for both personas; a
missing or duplicate zone is shown as an error inside the picker and never
selects a fallback. Tab5's voice commands and labels are English; Stack-chan's
are Chinese, and the two platforms are distinguished by that language split.
The spoken English phrase is `ROON`; `hifi` is only an internal compatibility
action input, and the canonical action and station mode are `roon`.

### Hygge music mode and Benben Roon mode

The Hygge persona's **Music** row pushes `MusicScreen`. The screen is a
two-pane 1280×720 surface. While entering Music mode (until the first state and its cover have landed)
the whole screen shows `ListeningLoader` centred full-screen: listening.im's
five-bar waving mark (geometry, keyframes and CSS ease-in-out ported from
`shared/firmware/src/listening_mark.cpp`), laid out like WatchingLoader (mark,
"I'm Listening", indeterminate bar in the middle, "Starting..." at the
bottom). Opening Roon shows `RoonLoader` in the same layout instead: Roon's
left half-disc and four breathing waveform pills ported from Stack-chan's
`idle_loading_service.cpp` / `roon_mark.cpp`, with the brand line "Roon" and
the avatar accent on the indeterminate bar. Track switches do not bring the
loader back. The WatchingLoader
itself uses the same order (mark, brand, bar, "Starting..."). Opening sends a silent
pause only for a lingering local listening player; Roon playback is left
alone. Today's quote poster is prefetched by the shelf into a PSRAM cache per
theme and rendered by the quote screen when the station is unreachable.

Music's pane order is persona-specific. Hygge keeps the original 512 px queue
on the left and 768 px playback pane on the right. Benben mirrors both the
positions and widths: the wide 768 px playback pane (cover, progress and
gestures) is on the left, and the narrow 512 px queue is on the right. The
pane contents and their internal layouts do not change.

The light theme follows the stone scale app-wide: in Music the queue pane is
stone-300 with white playlist cards and stone-300 number tiles, and the playback
pane is white with a stone-300 progress track; other light screens use a
stone-300 page background so white cards stay distinct (stone-900/600 text). The shelf-embedded Settings screen's top-left back label
reads "Settings". The 512 px queue pane is the
opaque `queue` playlist (no header row): scrollable track cards (rounded number tile `01`, `02`, … + title + artist),
the current `index` outlined in the selection border colour (dark grey in light mode, darker grey in dark) with its number bolded in the selection text colour (black in light mode, amber in dark); tapping a card sends `select` with its index and
the list scrolls the active card into view. The first card starts at y=16, the same top offset as
the playback-pane cover. The 768 px playback pane stacks, with
space-between: the clean 560×560 RGB565 `/music/cover` tile at the top (one
key for playing and paused, top slightly below the first playlist card for
optical alignment), a cover-width (560 px) progress block (bar + elapsed/total
time beneath; hidden for the schedule resting poster), and a cover-width
single-row title/artist block — both at body size and bold (1 px text-outline
stroke), title left-aligned, artist right-aligned — followed by a cover-width
8 px progress bar and a separate elapsed/total time row, so the bar sits
vertically centred between the title row and the time row. Opening the screen
sends a `pause` control first, so lingering station playback never auto-plays
on entry. There are no transport buttons: a transparent gesture layer over
the whole playback pane mirrors P4X — tap = play/pause, swipe left/right =
previous/next, swipe up = volumeup, swipe down = exit Music (pop back to the
shelf/playlist page) — and tapping a playlist
card sends `select` through `POST /music/control`. The title/artist row is split into two equal flex halves with an amber message
label between them (centred) for station errors/loading. While the station is
unavailable the progress track stays visible as an empty bar with `--:--`
times; the resting schedule poster also shows an empty bar with `0:00` and the
first timetable track's duration; playlist/gesture track switching is ignored
until a state fetch succeeds again. Three failed polls in a row (or a repeated
wrong-source response in listening mode) leave listening and open Hygge's
quote. Roon keeps its error surface instead of immediately falling back to
another source. Both music modes also have the same quiet clock as Stack-chan:
seven minutes without playback or a track change returns to the persona's
standby screen (Benben's Clock, Hygge's Quote). Playing, including a loading
state, resets that clock; a changed title/artist resets it even while paused.
A stopped/disappeared track and a resting timetable poster do not. A downward
swipe always returns to the shelf, even when the station or source is
unavailable. A 250 ms timer advances the progress bar
locally from `position`/`duration` between the 1 s state polls.

State is polled by a worker task (never on the LVGL task); a control response
invalidates any in-flight state poll (serial check) and always re-arms the poll
(without the re-arm the poll flag would stay set and the screen would freeze
on a stale "Station unavailable"), so a stale pre-switch position can never
land after a track change; a control error is shown in the centred status slot, while the
automatic pause on entry stays silent; a cover change
fetches the 1.8 MB RGB565 frame with `station::http_get_binary` into PSRAM. For
`source == "listening"` the screen opens `/music/audio?offset=...` with
`station::http_stream_binary` (30 s socket timeout), buffers ~300 ms of 48 kHz
stereo s16le PCM in PSRAM before opening `audio_output_open` (so the first I2S
writes never underrun while the station/ffmpeg ramp up), buffers partial
frames to 4-byte alignment and writes chunks to `audio_output_write`; control
POST responses already carry the new state and are applied directly; track switch or
pause/exit increments the audio generation so the callback stops and closes the
output, and the audio task reschedules state immediately so the new track's
stream opens without waiting for the 1 s poll;
`volume` is applied with `audio_output_apply_volume` and the saved volume is
restored on exit. A `schedule` state is the portal timetable resting poster;
its play button starts that hour's window on the local listening player.

`MusicScreen::Mode::Roon` keeps the same pane contents and palette as
Listening.im (no heavy/extra source header), including the persona-specific
pane order above, but constructs every state request
and control with `mode=roon` and accepts only `source=roon` (plus
`source=none` for pairing/zone errors). Both personas can open either Music
mode on Tab5; the accent (progress fill, message, dark selection) follows the
active avatar — amber for Hygge, sky blue for Benben. Every state/control/audio
request carries `member=benben|hygge`; the station keeps separate listening
timetables and players per avatar so Listening.im shows the corresponding
avatar's list. A listening or schedule response is rejected rather than
borrowed in Roon mode. Its playback metadata is `target=external`,
`engine=roon`: the screen is a cover/queue/remote for the selected external
zone. It never opens `/music/audio`, never applies the zone volume to the Tab5
DAC and has no local AirPlay integration. Roon state and controls therefore
cannot fall back to listening.im, and exiting leaves the external zone
playing. The selected zone's label appears transiently (about three seconds)
on entry in the existing centred message slot; it is not a persistent source
header. The palette and pane contents stay shared with Listening.im, with the
avatar accent applied.
The chosen member and theme persist in NVS (`settings_shelf_benben`,
`settings_shelf_dark`); member identity also drives the shelf accent (Benben
sky blue, Hygge amber).

Benben's clock is its own full-screen screen: the digits use the Agdasima Bold
resource generated from Benben's clock typeface, the host `/clock` endpoint
supplies epoch plus three provider percentages, and `eco_screen::hold_awake`
keeps the panel lit while the clock is open. The clock does not expose P4X
mic/camera badges.

The face is drawn from four digit cells rather than one string: each digit
sits in a cell as wide as the widest digit, so a `1` does not make the clock
narrower than a `0` and the row under it does not move when the minute rolls
over. The colon is the `:` glyph's two squares replaced by two round dots —
their places are read off the glyph's ink box and the pair is centred on the
digits' ink (LVGL's glyph box against the font's baseline) — lit together for
a second, dark for a second: the P4X's colon rule, one second per state
change, not a fast flicker. The token row follows the P4X's rule too: the
first bar starts where the hour's ink starts, the last ends where the
minute's ink ends, and the one between them sits in the middle, so the row is
centred under the clock instead of under a fixed box. The provider names
(Zhipu, Kimi, MiniMax) sit under their bars in a second Agdasima Bold
resource at 32px — the 400px clock face carries only the digits and the colon
— and the digits and the bars are one composition, centred vertically on the
panel from the digits' ink rather than from their line box. The face is a
400px font, whose glyph boxes are taller than the 255px the small LVGL font
format holds, so the build runs with `CONFIG_LV_FONT_FMT_TXT_LARGE`.

The clock owns the screen: the top bar (the back chevron, the "Clock" title
and the speaker) and the provider names are hidden until the clock is
tapped, so the resting face is just the digits and the bars. Tapping asks the
host to say what the bars mean: the host serves `/clock/voice` as 48 kHz
stereo s16le PCM (the P4X's own spoken line — the hours tier is what is
spoken, a spent weekly or monthly window spends the provider — synthesized by
MiniMax first and Fish Audio after it, cached by its text) and the device
streams it into `audio_output_write`. The bar and the names appear while the
voice plays and hide again when it ends; the bars never move. Swiping down
leaves the clock for the videos behind it.

Hygge's quote is a menu-opened full-screen 1280×720 RGB565 poster fetched from
the host `/quote?offset=&theme=`. While the poster is in flight, writing.im's
V4 Ink Fill replaces the old static loading card: five bands fill the nib on a
4.4 s cycle, the hole pulses and three ripples fade. A fast or prefetched poster
waits in PSRAM until that whole cycle has played; a slow poster appears as soon
as both conditions hold, never before. `WritingLoader` rasterises one reusable
240×240 RGB565A8 frame in PSRAM at 20 fps rather than adding a PNG sequence to
the nearly-full resources partition. The animation frame has no dark tile:
only the nib, filling ink bands, breather hole and ripples are drawn. While
loading, the full-screen loader covers the previous poster with the theme
background so only that icon and the `Loading Quote ...` caption are visible;
success, errors, day changes and exit stop its timer, and screen destruction
frees the frame. The host renders the walkingweekend quote in
Hygge's Handlee personality face (regular weight, no date) over a full-bleed
photo with a dynamic, semi-transparent dark bottom panel shared by both
themes; the author stays right-aligned on the last quote line when that line
leaves more than half its width free, otherwise it wraps to a new line. An
amber icon slot before the author is left blank in the poster and reported by
`/quote/layout` (`slot` x/y/w/h); the Tab5 draws an amber dash there while
idle and replaces it with an amber speaker icon while narration is active.
The amber dash / speaker indicator is hidden whenever the writing loader is
actually on screen, including the deferred reveal of a fast or cached poster;
error messages without a poster also clear the old slot so a stale dash cannot
float over the animation or error card. Taps are ignored until the poster is
presented, so narration cannot start for the previous quote while a day or
random poster is still loading. The Tab5 streams the body straight
into a PSRAM frame buffer (`http_get_binary`, no large internal-heap copy).
There is no on-screen back button: swipe right advances a date, swipe left
goes back to the previous date, swipe up asks `/quote/random?exclude=<day>`
for a random quote and loads it through the same `day=MM-DD` poster/layout
protocol (with `/quote/voice?day=` for narration), and swipe down exits to
the shelf's videos tab. Date browsing keeps its `offset=` cursor, so a later
left/right swipe resumes from the last date position. Tapping the poster
toggles spoken narration: mirroring P4X Hygge,
the host composes a five-segment reading once a day through the shared LLM
chain (Kimi → MiniMax → Ollama), keeps it under
`~/.cache/hygge-tab5/quote_say/v2/<MM-DD>.txt`, falls back to the verbatim
quote + author when composition fails, and synthesizes it in Hygge's Fish
voice (`/quote/voice?offset=`, cached 48 kHz stereo s16le PCM; random quotes
use `day=<MM-DD>`). While preparing, `/quote/voice/status` reports the shared
text → voice → ready progress, and the device draws a 6 px Hygge-amber bar
flush across the bottom edge (full width) that advances with that progress and
hides when playback starts. The device waits 1 s before starting playback and
streams the PCM straight into `audio_output_write`. Voice needs
`FISH_AUDIO_KEY` (or `FISH_API_KEY`) plus the
LLM provider env in the station environment; `station.sh` loads the gitignored
`tab5/.env` for these. The station is an independent host process; only
upstream quote data and approved assets are shared with the P4X duo station.


## ES7210 microphone capture

Tab5's dual-mic ADC (ES7210, I2C 0x40) sits on the same I2S0 port as the
ES8388 DAC (MCLK G30, BCLK G27, WS G29, DIN G28 from ES7210, DOUT G26 to
ES8388). `es8388.c` now creates a duplex I2S channel (`rx` when `din_gpio` is
wired) and exposes `es8388_mic_open/close/read`; `devices/es7210` brings the
ADC up with M5Unified's Tab5 register table once the BSP mic path opens.
The BSP exposes `BSP_AUDIO_CAP_INPUT` and `bsp_audio_mic_open/close/read`.

`app/voice/voice_service.cpp` runs a capture task: light mode = microphone
on, dark mode = microphone off; `audio_output_open/close` signal playback so
capture yields the I2S port before any playback reclock (no echo/false
triggers). It opens at 16 kHz stereo s16, mixes the two microphones to mono
and computes RMS/peak. The harness `voice` command reports
`mic/rms/peak/blocks` for verification without making sound (`voice reset`
clears counters). This is the capture foundation for the P4X ESP-SR command
migration (MultiNet7 model partition + wake models are the next slice).

## Voice commands, wake word and local actions

The microphone path has three layers. `voice_service` captures ES7210 stereo at
16 kHz, mixes to mono, computes RMS/peak and feeds the engine only when the
microphone is allowed (light mode) and playback is not active. The `voice_engine`
task consumes mono 16 kHz s16 steps (160 samples = 10 ms) and runs:

1. **microWakeWord** (`voice_wake`, frontend from
   `components/micro_speech_features`, TFLite Micro from
   `espressif/esp-tflite-micro`): the embedded `hygge` ("哈吉哈吉", cutoff 0.25)
   or `benben` ("本本本本", cutoff 0.60) model is selected by
   `settings_shelf_benben()` and reloaded when the shelf member changes. Model
   data is embedded from `app/voice/models/*.tflite` (copied from the P4X shared
   firmware). The wake tensor arena and variable arena are in PSRAM.
2. **ESP-SR MultiNet7 English** (`voice_command_service`, esp-sr 2.6.2):
   `esp_srmodel_init("model")` reads the 3 MB `model` partition built by the
   IDF build; `commands_en.txt` lives in `esp_sr/model/fst/` and is pulled in
   through `CONFIG_ESP_SR_EXTERNAL_MODEL_PATH`. A detection opens a 6 s
   command window (`voice_command_begin` / `feed` / `end`), re-chunked to the
   model's 512-sample chunks.
3. **Local actions** (`voice_actions`): matched ids map to action names
   (`clock`, `quote`, `music`, `roon`, `video`, `exit`, `chooser`, transport
   verbs). ID 5 is the English phrase `ROON,RoN` and always emits canonical
   `roon`; a legacy `hifi` action string is accepted only as an internal
   compatibility alias, never as a spoken model phrase.
   UI actions are marshalled to the LVGL thread and, after the persona/source
   gate, return to the shelf root (`screen_manager.top()`) before opening
   clock/quote/music/Roon/video tab/avatar chooser; `exit` pops. Transport
   verbs POST to the station `/music/control` from a short-lived worker task
   (`stop` maps to `pause`), using `mode=roon` while the Roon screen is active
   and `mode=listening` for Hygge. Benben transport with no active Roon
   surface is ignored rather than falling back to Hygge's timetable.

The engine task **must** use an internal-RAM stack: `esp_srmodel_init()` maps
the model partition via SPI flash with caches disabled, and IDF asserts the
stack is sane in that window (a PSRAM stack crashes there). P4X also learned
that the task must yield at least one tick (`CONFIG_FREERTOS_HZ=100` makes
`pdMS_TO_TICKS(1)` zero ticks, which starved the main task and produced the
white screen at boot).

Wake feedback: the 6 s command window is shown by blinking the shelf's
top-right avatar image (600 ms toggle, 40% dim). Full-screen modes that hide
the shelf toolbar (Music and Quote) show the same avatar card at the same
top-right position while `voice_engine_status().state` is `listen`, and hide
it again when the window ends (`app/voice/voice_wake_avatar.*`).

Verification hooks (`CONFIG_HARNESS`): `voice` reports mic/engine status;
`voicecmd <action>` injects a local action; `voicepcm begin|add <b64>|run
[listen]` replays 16 kHz mono s16le PCM through the same wake → command
cascade without making any sound. `simulator/verify/voice_actions.txt` covers
the UI action routing on the host simulator. `simulator/verify_roon.py` builds
the simulator, points it at a loopback mock station and asserts menu/voice
routing, source rejection, blank queues, pairing/zone errors and zero local
Roon audio while saving captures (`nix develop -c python3
simulator/verify_roon.py`). `simulator/verify_music_idle.py` shortens only the
simulator's quiet-clock timeout and checks Roon pause timeout, playing
keepalive, paused track-change reset and Listening.im pause timeout against
the same mock. Every timeout also compares the panel with a fresh Clock/Quote
capture, and a second Hygge instance covers the Quote fallback (`nix develop
-c python3 simulator/verify_music_idle.py`). `simulator/verify_music_layout.py`
checks both personas and both music modes: Benben's 768 px playback / 512 px
queue mirror and Hygge's original order, including cover tap, next/previous,
volume/exit swipes and queue selection (`nix develop -c python3
simulator/verify_music_layout.py`). `simulator/verify_power_button.py` checks
the chooser's Power off text and icon separately in light and dark themes,
verifies a tap exits through the simulator's shutdown path, and uses
`SIMULATOR_POWER_OFF_FAIL_ONCE=1` to check the failure notice/re-enabled retry
(`nix develop -c python3 simulator/verify_power_button.py`).
`esp_sr/check_commands.py` guards the phrase-id →
action table against `commands_en.txt`, including ID 5's ROON mapping and the
retirement of the old spoken HIFI phrase.

Flash layout (`esp32p4/partitions.csv`): factory 4.5 MB at `0x20000`,
resources 7 MB at `0x4a0000`, model 3 MB at `0xba0000`. The IDF build invokes
esp-sr's `movemodel.py`, which packs the built-in `mn7_en` plus our `fst`
commands into `build/srmodels/srmodels.bin`; `idf.py flash` writes app,
resources and model in one pass.

## Onboard MIPI-CSI camera (SC2356 / SC202CS driver)

The Tab5's onboard 2 MP sensor sits on the internal I2C bus (`G31/G32`,
shared with touch/expanders/audio) at SCCB address `0x36`; the BSP exposes
the bus through `bsp_bus_get_i2c_handle(0)` (esp-devkit). M5Stack's docs call
the part SC2356, but its chip ID reads `0xeb52` — the SC202CS driver in
`esp_cam_sensor` is the matching one (`CONFIG_CAMERA_SC202CS=y`). `CAM_RST`
(PI4IOE1 pin 6) is driven by `tab5.c` at boot; `CAM_MCLK` is a 24 MHz LEDC
signal on `G36`. The DSI backlight owns LEDC timer0/channel0, so that BSP
timer and the camera's timer1/channel1 are both pinned to `LEDC_USE_PLL_DIV_CLK`
otherwise the second timer fails with a clock conflict.

`app/camera/csi_camera.cpp` wraps `esp_video` 2.6.0 (`esp_video_init_with_flags`
with `ISP | MIPI_CSI`) and exposes a V4L2 MMAP RGB565 stream at 1280×720 with
two buffers (`app/idf_component.yml` adds the dependency; DVP is disabled and
`CONFIG_ESP_VIDEO_ENABLE_ISP_PIPELINE_CONTROLLER=y` runs the `esp_ipa` AE/AWB
pipeline). ESP32-P4 silicon below rev 3.0 has no ISP black-level correction,
so the sensor's raw pedestal shows as a pink cast; after init the driver clears
the SC202CS black-level target registers `0x3907/0x3908` to zero (the M5Tab5
BSP workaround). `esp_video` re-initializes the sensor each time, so the clear
runs after every init.

Two hardware/software facts drive the layout:

- **Core 0 only.** `DW_GDMA` is a shared private interrupt group created by
  the DSI display on core 0. Allocating another channel on core 1 fails with
  `dw_gdma_install_channel_interrupt ... alloc interrupt failed`, so both the
  preview task (`CameraScreen::capture_task`) and the snapshot task are pinned
  to core 0.
- **PSRAM budget.** The CSI driver's backup-element mode needs at least two
  V4L2 buffers (`CONFIG_ESP_VIDEO_DISABLE_MIPI_CSI_DRIVER_BACKUP_BUFFER=y`),
  which is 3.7 MB of PSRAM for 1280×720 RGB565. The ISP/sensor setup also
  keeps ~3 MB PSRAM after the file is closed. `CsiCamera::close()` therefore
  calls `esp_video_deinit_with_flags(ISP | MIPI_CSI)` when the last handle
  closes, returning that memory for the shelf/player and for the next
  capture. A snapshot encodes straight out of the dequeued MMAP frame via
  `image_encode_into` into one ~930 KB PSRAM buffer — no 1.8 MB frame copy —
  and releases the V4L2 buffer afterwards; the very first frames after
  `STREAMON` are black, so `snapshot()` dequeues 45 warm-up frames before
  encoding.

Product entry: **Settings → Camera** (`HomeScreen`, device only) opens
`CameraScreen`. `Video Input` stays the USB-UVC path; the two sit next to each
other under Device and the onboard camera is available with or without a USB
camera attached. The preview copies a 640×360 nearest-neighbor frame about
4 times a second into one of two PSRAM buffers (copying/refreshing at full
rate caused DSI FIFO underruns); `Snap` runs `CsiCamera::snapshot()` on the
capture task, shows `Snapshot OK (N B)` for 2 s and pauses the preview. The
harness covers the path without sound: `camera probe|scan|preview|stop|snap`
(`camera snap` streams the JPEG as `#D <base64>` lines followed by
`#END <bytes>`). Adding the camera menu icon changed `resources.bin`, so a
device update must flash the resources partition (`0x4a0000`) as well as the
app.
