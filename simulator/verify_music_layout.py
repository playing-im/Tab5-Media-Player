#!/usr/bin/env python3
"""Verify Benben's mirrored Music layout without changing Hygge's.

Run through the flake:

    nix develop -c python3 simulator/verify_music_layout.py

For both Roon and Listening.im, pixel checks prove the playback/queue panes'
positions and widths, and taps/swipes prove that playback gestures follow the
cover while track selection follows the queue. Benben is cover-left 768 / queue-right
512; Hygge stays queue-left 512 / cover-right 768.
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

COVER = (255, 255, 255)
CARDS = (214, 211, 209)


def rgb_at_logical(path: Path, x: int, y: int) -> tuple[int, int, int]:
    """Read one pixel from the raw portrait capture using landscape coords."""
    # JPEG uses 4:2:0 here, so crop an aligned 2x2 block rather than a
    # potentially odd-coordinate 1x1 pixel (which ffmpeg rejects).
    raw_x = y & ~1
    raw_y = (1279 - x) & ~1
    pixel = subprocess.check_output(
        [
            "ffmpeg", "-v", "error", "-i", str(path),
            "-vf", f"crop=2:2:{raw_x}:{raw_y},format=rgb24",
            "-frames:v", "1", "-f", "rawvideo", "-",
        ]
    )
    assert len(pixel) == 12, (path, x, y, len(pixel))
    return pixel[0], pixel[1], pixel[2]


def verify(sim: Path, out: Path, show_log: bool, *, member: str) -> None:
    station = MockStation()
    out.mkdir(parents=True, exist_ok=True)
    cover_left = member == "benben"
    boundary = 768 if cover_left else 512
    cover_x = 384 if cover_left else 896
    cards_x = 1024 if cover_left else 256
    with tempfile.TemporaryDirectory(prefix="tab5-music-layout-nvs-") as temp:
        nvs = Path(temp) / "nvs.toml"
        shelf_member = 1 if cover_left else 0
        nvs.write_text(
            f"[tab5mediaplayer]\nshelfmember: u8 = {shelf_member}\nshelfdark: u8 = 0\n",
            encoding="utf-8",
        )
        os.environ["TAB5_STATION_HOST"] = "127.0.0.1"
        os.environ["TAB5_STATION_PORT"] = str(station.port)
        os.environ["SIMULATOR_NVS_PATH"] = str(nvs)
        os.environ.setdefault("SIMULATOR_SDCARD_PATH", str(ROOT / "simulator" / "sdcard"))
        os.environ.setdefault("SIMULATOR_USBH_MSC_PATH", str(ROOT / "simulator" / "usb"))
        os.environ.setdefault("SIMULATOR_USBH_UVC_PATH", str(ROOT / "simulator" / "uvc"))
        link = SimLink(str(sim), headless=True, log=show_log)
        harness = Harness(link, sys.stderr if show_log else None)

        def tap_logical(x: int, y: int) -> None:
            harness.tap(y, 1280 - x)

        def swipe_logical(x0: int, y0: int, x1: int, y1: int) -> None:
            harness.down(y0, 1280 - x0)
            time.sleep(0.08)
            for step in range(1, 5):
                x = x0 + (x1 - x0) * step // 4
                y = y0 + (y1 - y0) * step // 4
                harness.move(y, 1280 - x)
                time.sleep(0.05)
            harness.up()
            time.sleep(0.8)

        def assert_layout(path: Path) -> None:
            # Sample 32 px to either side of the required 768/512 boundary,
            # along the empty bottom row. This checks both position and width.
            left_expected = COVER if cover_left else CARDS
            right_expected = CARDS if cover_left else COVER
            for x, expected, label in (
                (boundary - 32, left_expected, "left"),
                (boundary + 32, right_expected, "right"),
            ):
                actual = rgb_at_logical(path, x, 710)
                distance = max(abs(a - b) for a, b in zip(actual, expected))
                assert distance <= 12, (
                    f"{path.name}: {label} pane at logical x={x} is {actual}, "
                    f"expected {expected} (channel distance {distance})"
                )

        def check_mode(mode: str) -> None:
            station.set_scenario("roon" if mode == "roon" else "listening")
            before = station.count_state(mode, member)
            harness.cmd(f"voicecmd {mode if mode == 'roon' else 'music'}")
            deadline = time.monotonic() + 5
            while station.count_state(mode, member) == before:
                if time.monotonic() >= deadline:
                    raise AssertionError(f"{member} {mode} did not load")
                time.sleep(0.1)
            time.sleep(3.0)
            path = out / f"{member}_{mode}_layout.jpg"
            harness.capture(str(path))
            assert_layout(path)

            # Cover gestures and queue selection must follow the swapped panes.
            controls_before = len(station.controls)
            tap_logical(cover_x, 300)
            time.sleep(1.0)
            playpause = [
                control for control in station.controls[controls_before:]
                if control["control"] == "playpause"
            ]
            assert playpause and playpause[-1]["member"] == member and playpause[-1]["mode"] == mode, (
                f"{member} {mode}: cover tap did not reach playpause"
            )
            tap_logical(cards_x, 60)
            time.sleep(1.0)
            selected = [
                control for control in station.controls[controls_before:]
                if control["control"] == "select"
            ]
            assert selected and selected[-1]["member"] == member and selected[-1]["mode"] == mode, (
                f"{member} {mode}: queue tap did not reach select"
            )

            for x0, x1, expected in (
                (cover_x - 120, cover_x + 120, "next"),
                (cover_x + 120, cover_x - 120, "previous"),
            ):
                before_gesture = len(station.controls)
                swipe_logical(x0, 300, x1, 300)
                changed = [
                    control for control in station.controls[before_gesture:]
                    if control["control"] == expected
                ]
                assert changed and changed[-1]["member"] == member and changed[-1]["mode"] == mode, (
                    f"{member} {mode}: cover swipe did not reach {expected}"
                )

            before_gesture = len(station.controls)
            swipe_logical(cover_x, 400, cover_x, 200)
            volume = [
                control for control in station.controls[before_gesture:]
                if control["control"] == "volumeup"
            ]
            assert volume and volume[-1]["member"] == member and volume[-1]["mode"] == mode, (
                f"{member} {mode}: upward cover swipe did not reach volumeup"
            )

            # A downward swipe on the playback pane is the documented exit.
            swipe_logical(cover_x, 200, cover_x, 400)
            stopped_at = station.count_state(mode, member)
            time.sleep(1.5)
            assert station.count_state(mode, member) == stopped_at, (
                f"{member} {mode}: downward cover swipe did not exit"
            )
            print(
                f"PASS {member} {mode}: layout + tap/select + next/previous/volume/exit",
                flush=True,
            )

        try:
            harness.wait_ready()
            harness.imu(["rot90"])
            time.sleep(1.5)
            check_mode("roon")
            check_mode("listening")
        finally:
            harness.quit()
            link.close()
            station.close()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sim", type=Path, help="existing simulator binary (skips build)")
    parser.add_argument("--out", type=Path, default=ROOT / "captures" / "music-layout")
    parser.add_argument("--log", action="store_true", help="show simulator logs")
    args = parser.parse_args()
    sim = args.sim or build_simulator()
    try:
        verify(sim.resolve(), args.out.resolve(), args.log, member="benben")
        verify(sim.resolve(), args.out.resolve(), args.log, member="hygge")
    except (AssertionError, HarnessError, subprocess.CalledProcessError) as error:
        print(f"FAIL: {error}", file=sys.stderr, flush=True)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
