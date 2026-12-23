#!/usr/bin/env python3
"""Verify the shared Roon / Listening.im quiet clock on the real simulator.

Run through the flake (the script builds the simulator incrementally):

    nix develop -c python3 simulator/verify_music_idle.py

SIMULATOR_MUSIC_IDLE_TIMEOUT_MS shortens only the simulator's seven-minute
clock. The mock station never contacts Roon or listening.im. The checks cover
paused playback, continuing playback, a paused track change, and Listening.im.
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


def verify(sim: Path, out: Path, show_log: bool) -> None:
    station = IdleStation()
    out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="tab5-music-idle-nvs-") as temp:
        nvs = Path(temp) / "nvs.toml"
        nvs.write_text(
            "[tab5mediaplayer]\nshelfmember: u8 = 1\nshelfdark: u8 = 0\n",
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

        def open_mode(mode: str) -> float:
            before = station.count_state(mode, "benben")
            harness.cmd(f"voicecmd {mode if mode == 'roon' else 'music'}")
            deadline = time.monotonic() + 5
            while station.count_state(mode, "benben") == before:
                if time.monotonic() >= deadline:
                    raise AssertionError(f"{mode} did not fetch its first state")
                time.sleep(0.1)
            # Let the response reach apply_state before starting a timing check.
            time.sleep(0.4)
            return time.monotonic()

        def assert_still_polling(mode: str, seconds: float = 1.5) -> None:
            before = station.count_state(mode, "benben")
            time.sleep(seconds)
            after = station.count_state(mode, "benben")
            assert after > before, f"{mode} left the screen while it should be alive"

        def wait_for_standby(mode: str, label: str) -> None:
            # A successful poll arrives about once a second. Wait for a full
            # two seconds with no poll: onExit has then removed the timer, not
            # merely left one slow request in flight.
            deadline = time.monotonic() + (TIMEOUT_MS / 1000) + 8
            last_count = station.count_state(mode, "benben")
            last_change = time.monotonic()
            while time.monotonic() < deadline:
                time.sleep(0.2)
                count = station.count_state(mode, "benben")
                if count != last_count:
                    last_count = count
                    last_change = time.monotonic()
                elif time.monotonic() - last_change >= 2.0:
                    harness.capture(str(out / f"{label}.jpg"))
                    return
            raise AssertionError(f"{mode} is still polling after seven quiet minutes")

        try:
            harness.wait_ready()
            harness.imu(["rot90"])
            time.sleep(1.5)

            # Paused Roon, no track change: the screen must time out.
            station.set_scenario("roon")
            station.roon_playing = False
            open_mode("roon")
            assert_still_polling("roon")
            wait_for_standby("roon", "roon_paused_standby")

            # Continuing playback resets the clock on every state. Pausing it
            # afterwards lets the very same screen time out.
            station.roon_playing = True
            open_mode("roon")
            time.sleep((TIMEOUT_MS / 1000) + 1.5)
            assert_still_polling("roon")
            station.roon_playing = False
            wait_for_standby("roon", "roon_play_then_pause_standby")

            # A new title is activity even while paused. This check lands
            # after the ORIGINAL entry would have expired, but before the new
            # track's own quiet clock does.
            station.track_title = "First quiet track"
            entered_at = open_mode("roon")
            time.sleep(2.0)
            before = station.count_state("roon", "benben")
            station.track_title = "Second quiet track"
            deadline = time.monotonic() + 4
            while station.count_state("roon", "benben") == before:
                if time.monotonic() >= deadline:
                    raise AssertionError("the changed track was never polled")
                time.sleep(0.1)

            # Cross the ORIGINAL entry's deadline plus the one-second check
            # interval. The changed track is only ~2–3 seconds old here, so a
            # poll in this window proves that its own clock was really reset.
            check_at = entered_at + (TIMEOUT_MS / 1000) + 1.5
            while time.monotonic() < check_at - 1.3:
                time.sleep(0.05)
            before = station.count_state("roon", "benben")
            while time.monotonic() < check_at:
                time.sleep(0.05)
            assert station.count_state("roon", "benben") > before, (
                "the paused track change did not reset the quiet clock"
            )
            wait_for_standby("roon", "roon_changed_track_standby")

            # Listening.im uses the identical rule and returns to the same
            # persona standby screen (Benben's Clock in this NVS profile).
            station.set_scenario("listening")
            open_mode("listening")
            assert_still_polling("listening")
            wait_for_standby("listening", "listening_paused_standby")

            assert station.audio_requests == 0, "a paused test opened local audio"
            print(
                "PASS: Roon pause timeout + playing keepalive + paused track-change reset "
                "+ Listening.im pause timeout",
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
        verify(sim.resolve(), args.out.resolve(), args.log)
    except (AssertionError, HarnessError, subprocess.CalledProcessError) as error:
        print(f"FAIL: {error}", file=sys.stderr, flush=True)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
