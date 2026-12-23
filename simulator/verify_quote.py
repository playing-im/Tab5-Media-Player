#!/usr/bin/env python3
"""Capture Hygge Quote's writing.im V4 loading animation against a slow mock.

Run through the flake:

    nix develop -c python3 simulator/verify_quote.py

The quote response is delayed seven seconds so the captures cover filling,
ripples, draining and the final poster. No production station is contacted.
"""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "esp-devkit" / "tools" / "harness"))
from harness import Harness, HarnessError, SimLink  # noqa: E402
from verify_roon import MockStation, build_simulator  # noqa: E402


def amber_dash_pixels(path: Path) -> int:
    """Count the quote footer's amber dash in the raw portrait capture."""
    raw = subprocess.check_output(
        [
            "ffmpeg", "-v", "error", "-i", str(path),
            # The whole author slot: catches both the footer dash and the
            # identically coloured voice glyph if either floats over a loader.
            "-vf", "crop=32:32:20:1228,format=rgb24",
            "-frames:v", "1", "-f", "rawvideo", "-",
        ]
    )
    count = 0
    for offset in range(0, len(raw), 3):
        r, g, b = raw[offset], raw[offset + 1], raw[offset + 2]
        if r > 180 and 120 < g < 220 and b < 100:
            count += 1
    return count


def amber_progress_pixels(path: Path, crop: str = "6:1280:714:0") -> int:
    """Count amber pixels in the full-width bottom preparation bar."""
    raw = subprocess.check_output(
        [
            "ffmpeg", "-v", "error", "-i", str(path),
            "-vf", f"crop={crop},format=rgb24",
            "-frames:v", "1", "-f", "rawvideo", "-",
        ]
    )
    count = 0
    for offset in range(0, len(raw), 3):
        r, g, b = raw[offset], raw[offset + 1], raw[offset + 2]
        if r > 180 and 120 < g < 220 and b < 100:
            count += 1
    return count


def poster_patch_rgb(path: Path) -> tuple[float, float, float]:
    """Average colour of a poster area away from the bottom bar and icon."""
    raw = subprocess.check_output(
        [
            "ffmpeg", "-v", "error", "-i", str(path),
            "-vf", "crop=80:80:100:200,format=rgb24",
            "-frames:v", "1", "-f", "rawvideo", "-",
        ]
    )
    count = len(raw) // 3
    return (
        sum(raw[0::3]) / count,
        sum(raw[1::3]) / count,
        sum(raw[2::3]) / count,
    )


def verify(sim: Path, out: Path, show_log: bool) -> None:
    station = MockStation(quote_delay=7.0)
    out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="tab5-quote-nvs-") as temp:
        nvs = Path(temp) / "nvs.toml"
        nvs.write_text("[tab5mediaplayer]\nshelfmember: u8 = 0\nshelfdark: u8 = 1\n", encoding="utf-8")
        os.environ["TAB5_STATION_HOST"] = "127.0.0.1"
        os.environ["TAB5_STATION_PORT"] = str(station.port)
        os.environ["SIMULATOR_NVS_PATH"] = str(nvs)
        os.environ.setdefault("SIMULATOR_SDCARD_PATH", str(ROOT / "simulator" / "sdcard"))
        os.environ.setdefault("SIMULATOR_USBH_MSC_PATH", str(ROOT / "simulator" / "usb"))
        os.environ.setdefault("SIMULATOR_USBH_UVC_PATH", str(ROOT / "simulator" / "uvc"))
        link = SimLink(str(sim), headless=True, log=show_log)
        harness = Harness(link, sys.stderr if show_log else None)
        try:
            harness.wait_ready()
            harness.imu(["rot90"])
            time.sleep(3.0)
            harness.cmd("voicecmd quote")
            stages = (
                (0.6, "00_filling_start"),
                (0.8, "01_filling_bands"),
                (1.4, "02_ripples"),
                (1.0, "03_draining"),
                (4.0, "04_poster"),
            )
            hashes = []
            for delay, label in stages:
                time.sleep(delay)
                path = out / f"quote_{label}.jpg"
                harness.capture(str(path))
                hashes.append(path.stat().st_size)
                print(f"captured {path}", flush=True)
            assert len(set(hashes[:4])) >= 3, f"loading frames did not change: {hashes}"

            # A visible poster raises the amber author dash above the loader.
            # Swiping to another day must hide it while the next quote loads —
            # otherwise the old yellow dash floats over the animation.
            poster_amber = amber_dash_pixels(out / "quote_04_poster.jpg")
            assert poster_amber > 10, f"poster author dash missing (amber={poster_amber})"
            harness.down(360, 380)
            time.sleep(0.08)
            for x in (460, 560, 660):
                harness.move(360, 1280 - x)
                time.sleep(0.06)
            harness.up()
            time.sleep(0.8)
            next_loading = out / "quote_05_next_day_loading.jpg"
            harness.capture(str(next_loading))
            loading_amber = amber_dash_pixels(next_loading)
            assert loading_amber == 0, (
                f"old author dash floats over next-day loader (amber={loading_amber})"
            )

            # Fast response returns while the loader is still in its 4.4 s
            # entrance and the poster is deferred on reveal_timer_. Tapping
            # during this window must not raise the old dash or voice icon.
            station.quote_delay = 0.5
            harness.down(360, 380)
            time.sleep(0.08)
            for x in (460, 560, 660):
                harness.move(360, 1280 - x)
                time.sleep(0.06)
            harness.up()
            time.sleep(1.0)
            harness.tap(360, 640)
            time.sleep(0.4)
            deferred = out / "quote_05b_deferred_reveal_tap.jpg"
            harness.capture(str(deferred))
            deferred_amber = amber_dash_pixels(deferred)
            assert deferred_amber == 0, (
                f"stale indicator returned during deferred reveal (amber={deferred_amber})"
            )
            assert amber_progress_pixels(deferred) == 0, (
                "a loading tap started narration and showed the progress bar"
            )
            with station._lock:
                assert not station.quote_voice_paths, station.quote_voice_paths
                assert not station.quote_voice_status_paths, station.quote_voice_status_paths
            harness.cmd("voicecmd exit")
            time.sleep(1.0)
            harness.capture(str(out / "quote_05_back.jpg"))

            # A fast response must NOT cut the entrance short: at 1 s V4 is
            # still on screen; the poster appears only after its 4.4 s cycle.
            station.quote_delay = 0.5
            harness.cmd("voicecmd quote")
            time.sleep(1.0)
            fast_wait = out / "quote_06_fast_still_loading.jpg"
            harness.capture(str(fast_wait))
            time.sleep(3.8)
            fast_poster = out / "quote_07_fast_after_full_cycle.jpg"
            harness.capture(str(fast_poster))
            poster_size = (out / "quote_04_poster.jpg").stat().st_size
            assert fast_wait.stat().st_size != poster_size, "fast poster cut V4 off at 1 s"
            assert fast_poster.stat().st_size == poster_size, (
                "poster did not appear after V4 completed",
                fast_poster.stat().st_size,
                poster_size,
            )

            # Upward swipe in Quote requests a random quote by day key instead
            # of walking the date offset. The random poster then restores the
            # amber author dash after its entrance.
            station.quote_delay = 0.0
            harness.down(500, 640)
            time.sleep(0.08)
            for y in (400, 300, 200):
                harness.move(y, 640)
                time.sleep(0.06)
            harness.up()
            time.sleep(1.0)
            with station._lock:
                paths = list(station.quote_paths)
            assert any(
                path.startswith("/quote/random?exclude=12-21") for path in paths
            ), paths
            assert any(path.startswith("/quote?day=12-22&") for path in paths), paths
            assert any(path.startswith("/quote/layout?day=12-22&") for path in paths), paths
            random_loading = out / "quote_08_random_loading.jpg"
            harness.capture(str(random_loading))
            assert amber_dash_pixels(random_loading) == 0, "dash floated over random loading"
            loading_patch = poster_patch_rgb(random_loading)
            time.sleep(4.0)
            random_poster = out / "quote_09_random_poster.jpg"
            harness.capture(str(random_poster))
            assert amber_dash_pixels(random_poster) > 10, "random poster author dash missing"
            assert max(
                abs(a - b)
                for a, b in zip(loading_patch, poster_patch_rgb(random_poster))
            ) > 20, (
                "loading surface still shows the previous poster",
                loading_patch,
            )

            # Tapping to prepare narration shows the full-width amber
            # progress bar flush with the bottom edge while the host writes
            # the reading and synthesizes its voice, then hides it at playback.
            poster_before = poster_patch_rgb(random_poster)
            assert max(poster_before) > 40, f"mock poster is too dark: {poster_before}"
            station.quote_voice_delay = 3.0
            harness.tap(360, 640)
            time.sleep(0.45)
            progress_text = out / "quote_10_voice_progress_text.jpg"
            harness.capture(str(progress_text))
            text_pixels = amber_progress_pixels(progress_text)
            flush_pixels = amber_progress_pixels(progress_text, "2:1280:718:0")
            assert text_pixels > 100, f"voice progress bar not visible (amber={text_pixels})"
            assert flush_pixels > 20, "voice progress bar is not flush with the bottom edge"
            poster_during = poster_patch_rgb(progress_text)
            assert max(abs(a - b) for a, b in zip(poster_before, poster_during)) < 12, (
                "progress bar hid or replaced the quote poster",
                poster_before,
                poster_during,
            )
            time.sleep(0.90)
            progress_voice = out / "quote_11_voice_progress_voice.jpg"
            harness.capture(str(progress_voice))
            voice_pixels = amber_progress_pixels(progress_voice)
            assert voice_pixels > text_pixels, (
                "voice progress did not advance",
                text_pixels,
                voice_pixels,
            )
            with station._lock:
                status_paths = list(station.quote_voice_status_paths)
                voice_paths = list(station.quote_voice_paths)
            assert any(path.startswith("/quote/voice/status?day=12-22") for path in status_paths), status_paths
            assert any(path.startswith("/quote/voice?day=12-22") for path in voice_paths), voice_paths

            time.sleep(3.8)
            progress_done = out / "quote_12_voice_progress_done.jpg"
            harness.capture(str(progress_done))
            done_pixels = amber_progress_pixels(progress_done)
            assert done_pixels == 0, f"voice progress bar stayed after playback (amber={done_pixels})"

            harness.cmd("voicecmd exit")
            time.sleep(1.0)
            print(
                "PASS: V4 loading frames + poster + day-loading dash guard "
                "+ random upward quote + voice progress bar + exit; "
                f"capture sizes={hashes}",
                flush=True,
            )
        finally:
            harness.quit()
            link.close()
            station.close()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sim", type=Path, help="existing simulator binary (skips build)")
    parser.add_argument("--out", type=Path, default=ROOT / "captures" / "quote")
    parser.add_argument("--log", action="store_true", help="show simulator logs")
    args = parser.parse_args()
    sim = args.sim or build_simulator()
    try:
        verify(sim.resolve(), args.out.resolve(), args.log)
    except (AssertionError, HarnessError) as error:
        print(f"FAIL: {error}", file=sys.stderr, flush=True)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
