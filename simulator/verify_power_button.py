#!/usr/bin/env python3
"""Verify the avatar chooser's top-right Power off button.

Run through the flake:

    nix develop -c python3 simulator/verify_power_button.py

The button must render icon + text in both themes and tapping it must invoke
TAB5's bsp_power_off path (the simulator models that as process exit 0).
SIMULATOR_POWER_OFF_FAIL_ONCE=1 additionally verifies visible failure feedback,
re-enablement and a successful retry.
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


def gray_crop(path: Path, w: int, h: int, x: int, y: int) -> bytes:
    return subprocess.check_output(
        [
            "ffmpeg", "-v", "error", "-i", str(path),
            "-vf", f"crop={w}:{h}:{x}:{y},format=gray",
            "-frames:v", "1", "-f", "rawvideo", "-",
        ]
    )


def verify(sim: Path, out: Path, show_log: bool) -> None:
    station = MockStation()
    out.mkdir(parents=True, exist_ok=True)
    try:
        for theme, shelf_dark, background in (("light", 0, 214), ("dark", 1, 27)):
            with tempfile.TemporaryDirectory(prefix=f"tab5-power-{theme}-") as temp:
                nvs = Path(temp) / "nvs.toml"
                nvs.write_text(
                    f"[tab5mediaplayer]\nshelfmember: u8 = 1\nshelfdark: u8 = {shelf_dark}\n",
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
                try:
                    harness.wait_ready()
                    harness.imu(["rot90"])
                    time.sleep(2.0)
                    harness.cmd("voicecmd avatar")
                    time.sleep(1.5)
                    harness.settle(2000)
                    path = out / f"power_button_{theme}.jpg"
                    harness.capture(str(path))

                    # The logical top-right (x 1050..1260, y 0..72) maps to the
                    # raw portrait top strip (x 0..70, y 10..228). Split it into
                    # the text band (upper raw rows) and icon band (lower raw
                    # rows) and require visible ink in both.
                    pixels = gray_crop(path, 70, 220, 0, 10)
                    text_ink = sum(
                        1 for value in pixels[:130 * 70] if abs(value - background) > 25
                    )
                    icon_ink = sum(
                        1 for value in pixels[130 * 70:] if abs(value - background) > 25
                    )
                    assert text_ink > 400, f"{theme}: Power off text not visible (ink={text_ink})"
                    assert icon_ink > 100, f"{theme}: power icon not visible (ink={icon_ink})"

                    assert link.proc.poll() is None, "simulator exited before power tap"
                    # Logical (1180, 36) -> raw panel coordinates (36, 100).
                    harness.tap(36, 100)
                    deadline = time.monotonic() + 2.0
                    while link.proc.poll() is None and time.monotonic() < deadline:
                        time.sleep(0.05)
                    assert link.proc.poll() == 0, (
                        f"{theme}: Power off tap did not shut down (exit={link.proc.poll()})"
                    )
                    print(
                        f"PASS {theme}: power icon+text visible + tap exits simulator power path",
                        flush=True,
                    )
                finally:
                    if link.proc.poll() is None:
                        harness.quit()
                    link.close()

        # Failure path: first tap returns ESP_FAIL (external USB power), the
        # page stays alive, shows changed status text, re-enables the button,
        # and a second tap succeeds.
        with tempfile.TemporaryDirectory(prefix="tab5-power-fail-") as temp:
            nvs = Path(temp) / "nvs.toml"
            nvs.write_text(
                "[tab5mediaplayer]\nshelfmember: u8 = 1\nshelfdark: u8 = 0\n",
                encoding="utf-8",
            )
            os.environ["TAB5_STATION_HOST"] = "127.0.0.1"
            os.environ["TAB5_STATION_PORT"] = str(station.port)
            os.environ["SIMULATOR_NVS_PATH"] = str(nvs)
            os.environ["SIMULATOR_POWER_OFF_FAIL_ONCE"] = "1"
            link = SimLink(str(sim), headless=True, log=show_log)
            harness = Harness(link, sys.stderr if show_log else None)
            try:
                harness.wait_ready()
                harness.imu(["rot90"])
                time.sleep(2.0)
                harness.cmd("voicecmd avatar")
                time.sleep(1.5)
                harness.settle(2000)
                before = out / "power_button_fail_before.jpg"
                after = out / "power_button_fail_after.jpg"
                harness.capture(str(before))
                harness.tap(36, 100)
                time.sleep(1.5)
                assert link.proc.poll() is None, "failed power off exited the simulator"
                harness.capture(str(after))
                before_pixels = gray_crop(before, 70, 220, 0, 10)
                after_pixels = gray_crop(after, 70, 220, 0, 10)
                changed = sum(
                    1 for a, b in zip(before_pixels, after_pixels) if abs(a - b) > 25
                )
                assert changed > 100, (
                    f"failed power off gave no visible status change (changed={changed})"
                )
                harness.tap(36, 100)
                deadline = time.monotonic() + 2.0
                while link.proc.poll() is None and time.monotonic() < deadline:
                    time.sleep(0.05)
                assert link.proc.poll() == 0, (
                    f"retry after failure did not power off (exit={link.proc.poll()})"
                )
                print(
                    "PASS failure: visible failure feedback + re-enabled retry exits",
                    flush=True,
                )
            finally:
                os.environ.pop("SIMULATOR_POWER_OFF_FAIL_ONCE", None)
                if link.proc.poll() is None:
                    harness.quit()
                link.close()
    finally:
        station.close()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sim", type=Path, help="existing simulator binary (skips build)")
    parser.add_argument("--out", type=Path, default=ROOT / "captures" / "power-button")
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
