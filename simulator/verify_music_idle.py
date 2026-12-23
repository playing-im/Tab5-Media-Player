#!/usr/bin/env python3
"""Verify the shared Roon / Listening.im quiet clock on the real simulator.

Run through the flake (the script builds the simulator incrementally):

    nix develop -c python3 simulator/verify_music_idle.py

SIMULATOR_MUSIC_IDLE_TIMEOUT_MS shortens only the simulator's seven-minute
clock. The mock station never contacts Roon or listening.im. Besides checking
that Music polling stops, every timeout compares the actual panel with a fresh
Clock or Quote capture, so a stalled poll or a return to the wrong screen fails.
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

TIMEOUT_MS = 5000


class IdleStation(MockStation):
    """The standard mock, with a track title the test can change in place."""

    def __init__(self) -> None:
        super().__init__()
        self.track_title = "First quiet track"

    def state(self, mode: str, member: str = "hygge") -> dict[str, object]:
        payload = super().state(mode, member)
        if mode == "roon" and payload.get("source") == "roon" and payload.get("title"):
            payload["title"] = self.track_title
        return payload


def image_mean_difference(actual: Path, expected: Path) -> float:
    """Mean grayscale channel difference (0–255), using the flake's ffmpeg."""
    def grayscale(path: Path) -> bytes:
        return subprocess.check_output(
            [
                "ffmpeg", "-v", "error", "-i", str(path),
                "-frames:v", "1", "-f", "rawvideo", "-pix_fmt", "gray", "-",
            ]
        )

    left = grayscale(actual)
    right = grayscale(expected)
    assert len(left) == len(right) and left, "standby captures have different sizes"
    return sum(abs(a - b) for a, b in zip(left, right)) / len(left)


def verify(sim: Path, out: Path, show_log: bool, *, member: str, full: bool) -> None:
    station = IdleStation()
    out.mkdir(parents=True, exist_ok=True)
    standby_action = "clock" if member == "benben" else "quote"
    # Quote deliberately lets its 4.4-second writing animation finish first.
    standby_settle_s = 1.2 if member == "benben" else 4.8
    with tempfile.TemporaryDirectory(prefix="tab5-music-idle-nvs-") as temp:
        nvs = Path(temp) / "nvs.toml"
        shelf_member = 1 if member == "benben" else 0
        nvs.write_text(
            f"[tab5mediaplayer]\nshelfmember: u8 = {shelf_member}\nshelfdark: u8 = 0\n",
            encoding="utf-8",
        )
        os.environ["TAB5_STATION_HOST"] = "127.0.0.1"
        os.environ["TAB5_STATION_PORT"] = str(station.port)
        os.environ["SIMULATOR_NVS_PATH"] = str(nvs)
        os.environ["SIMULATOR_MUSIC_IDLE_TIMEOUT_MS"] = str(TIMEOUT_MS)
        os.environ.setdefault("SIMULATOR_SDCARD_PATH", str(ROOT / "simulator" / "sdcard"))
        os.environ.setdefault("SIMULATOR_USBH_MSC_PATH", str(ROOT / "simulator" / "usb"))
        os.environ.setdefault("SIMULATOR_USBH_UVC_PATH", str(ROOT / "simulator" / "uvc"))
        link = SimLink(str(sim), headless=True, log=show_log)
        harness = Harness(link, sys.stderr if show_log else None)

        def state_count(mode: str) -> int:
            return station.count_state(mode, member)

        def open_mode(mode: str) -> float:
            before = state_count(mode)
            harness.cmd(f"voicecmd {mode if mode == 'roon' else 'music'}")
            deadline = time.monotonic() + 5
            while state_count(mode) == before:
                if time.monotonic() >= deadline:
                    raise AssertionError(f"{mode} did not fetch its first state")
                time.sleep(0.1)
            # Let the response reach apply_state before starting a timing check.
            time.sleep(0.4)
            return time.monotonic()

        def assert_still_polling(mode: str, seconds: float = 1.5) -> None:
            before = state_count(mode)
            time.sleep(seconds)
            after = state_count(mode)
            assert after > before, f"{mode} left the screen while it should be alive"

        def assert_standby_screen(label: str) -> None:
            # Compare against a freshly opened expected screen at nearly the
            # same time. A Music screen, shelf, or stalled loading page has a
            # large image difference; the Clock's blinking colon does not.
            time.sleep(standby_settle_s)
            actual = out / f"{member}_{label}.jpg"
            harness.capture(str(actual))
            harness.cmd(f"voicecmd {standby_action}")
            time.sleep(standby_settle_s)
            expected = out / f"{member}_{label}_expected_{standby_action}.jpg"
            harness.capture(str(expected))
            difference = image_mean_difference(actual, expected)
            assert difference < 12.0, (
                f"{member} did not reach {standby_action}: "
                f"image difference {difference:.2f} (expected < 12)"
            )
            print(f"{member} {label}: {standby_action} image diff {difference:.2f}", flush=True)

        def wait_for_standby(mode: str, label: str) -> None:
            # A successful poll arrives about once a second. Wait for a full
            # two seconds with no poll, then independently prove WHICH screen
            # is active. A stalled request alone cannot pass this check.
            deadline = time.monotonic() + (TIMEOUT_MS / 1000) + 8
            last_count = state_count(mode)
            last_change = time.monotonic()
            while time.monotonic() < deadline:
                time.sleep(0.2)
                count = state_count(mode)
                if count != last_count:
                    last_count = count
                    last_change = time.monotonic()
                elif time.monotonic() - last_change >= 2.0:
                    assert_standby_screen(label)
                    return
            raise AssertionError(f"{mode} is still polling after seven quiet minutes")

        try:
            harness.wait_ready()
            harness.imu(["rot90"])
            time.sleep(1.5)

            if full:
                # Paused Roon, no track change: the screen must time out.
                station.set_scenario("roon")
                station.roon_playing = False
                open_mode("roon")
                assert_still_polling("roon")
                wait_for_standby("roon", "roon_paused_standby")

                # Continuing playback resets the clock on every state. Pausing
                # afterwards lets the very same screen time out.
                station.roon_playing = True
                open_mode("roon")
                time.sleep((TIMEOUT_MS / 1000) + 1.5)
                assert_still_polling("roon")
                station.roon_playing = False
                wait_for_standby("roon", "roon_play_then_pause_standby")

                # A new title is activity even while paused. This check lands
                # after the ORIGINAL entry would have expired, but before the
                # new track's own quiet clock does.
                station.track_title = "First quiet track"
                entered_at = open_mode("roon")
                time.sleep(2.0)
                before = state_count("roon")
                station.track_title = "Second quiet track"
                deadline = time.monotonic() + 4
                while state_count("roon") == before:
                    if time.monotonic() >= deadline:
                        raise AssertionError("the changed track was never polled")
                    time.sleep(0.1)

                # Cross the ORIGINAL deadline plus the one-second check
                # interval. A poll here proves the changed track reset its clock.
                check_at = entered_at + (TIMEOUT_MS / 1000) + 1.5
                while time.monotonic() < check_at - 1.3:
                    time.sleep(0.05)
                before = state_count("roon")
                while time.monotonic() < check_at:
                    time.sleep(0.05)
                assert state_count("roon") > before, (
                    "the paused track change did not reset the quiet clock"
                )
                wait_for_standby("roon", "roon_changed_track_standby")

            # Both personas use the identical Listening.im rule. Benben must
            # land on Clock; Hygge must land on Quote.
            station.set_scenario("listening")
            open_mode("listening")
            assert_still_polling("listening")
            wait_for_standby("listening", "listening_paused_standby")

            assert station.audio_requests == 0, "a paused test opened local audio"
            scenarios = "Roon timeout/keepalive/track-change + " if full else ""
            print(
                f"PASS {member}: {scenarios}Listening.im timeout + visual {standby_action} checks",
                flush=True,
            )
        finally:
            os.environ.pop("SIMULATOR_MUSIC_IDLE_TIMEOUT_MS", None)
            harness.quit()
            link.close()
            station.close()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sim", type=Path, help="existing simulator binary (skips build)")
    parser.add_argument("--out", type=Path, default=ROOT / "captures" / "music-idle")
    parser.add_argument("--log", action="store_true", help="show simulator logs")
    args = parser.parse_args()
    sim = args.sim or build_simulator()
    try:
        verify(sim.resolve(), args.out.resolve(), args.log, member="benben", full=True)
        verify(sim.resolve(), args.out.resolve(), args.log, member="hygge", full=False)
    except (AssertionError, HarnessError, subprocess.CalledProcessError) as error:
        print(f"FAIL: {error}", file=sys.stderr, flush=True)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
