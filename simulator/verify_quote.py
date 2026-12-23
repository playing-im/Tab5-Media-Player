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
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "esp-devkit" / "tools" / "harness"))
from harness import Harness, HarnessError, SimLink  # noqa: E402
from verify_roon import MockStation, build_simulator  # noqa: E402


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
            harness.cmd("voicecmd exit")
            time.sleep(1.0)
            print(f"PASS: V4 loading frames + poster + exit; capture sizes={hashes}", flush=True)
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
