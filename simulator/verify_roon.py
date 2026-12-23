#!/usr/bin/env python3
"""Verify Benben Roon and Hygge listening against a loopback mock station.

Run through the flake (the script builds the simulator incrementally):

    nix develop -c python3 simulator/verify_roon.py

No Roon bridge is contacted. The mock covers the menu, canonical/legacy voice
entry, transport mode, source rejection, blank queues and pairing/zone errors;
JPEG captures are written to captures/roon/ by default.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlsplit

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "esp-devkit" / "tools" / "harness"))
from harness import Harness, HarnessError, SimLink  # noqa: E402

ZONE = "BearBlack / System Output"


class MockStation:
    def __init__(self) -> None:
        self._lock = threading.RLock()
        self.scenario = "roon"
        self.roon_playing = True
        self.state_modes: list[str] = []
        self.controls: list[dict[str, object]] = []
        self.zone_posts: list[dict[str, object]] = []
        self.zone_requests = 0
        self.audio_requests = 0
        self.zones = [
            {"zone_id": "zone-bearblack", "display_name": ZONE, "state": "playing"},
            {
                "zone_id": "zone-symphony",
                "display_name": "Symphony Desktop",
                "state": "paused",
            },
        ]
        self.selected_zone_id = "zone-bearblack"
        station = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, _format: str, *args: object) -> None:
                return

            def reply_json(self, payload: dict[str, object], status: int = 200) -> None:
                data = json.dumps(payload, ensure_ascii=False).encode("utf-8")
                self.send_response(status)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)

            def reply_bytes(self, data: bytes) -> None:
                self.send_response(200)
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)

            def do_GET(self) -> None:  # noqa: N802 — BaseHTTPRequestHandler API
                parsed = urlsplit(self.path)
                query = parse_qs(parsed.query)
                if parsed.path == "/health":
                    self.reply_json({"ok": True})
                    return
                if parsed.path == "/manifest":
                    self.reply_json(
                        {
                            "videos": [
                                {
                                    "id": "demo",
                                    "title": "Demo",
                                    "kind": "video",
                                    "author": "Mock",
                                }
                            ],
                            "local": [],
                            "stories": [],
                        }
                    )
                    return
                if parsed.path == "/poster":
                    width = int(query.get("w", ["160"])[0])
                    height = int(query.get("h", ["90"])[0])
                    self.reply_bytes(bytes(width * height * 2))
                    return
                if parsed.path == "/quote":
                    self.reply_bytes(bytes(1280 * 720 * 2))
                    return
                if parsed.path == "/quote/layout":
                    self.reply_json({"slot": {"x": 20, "y": 20, "w": 32, "h": 32}})
                    return
                if parsed.path == "/music/state":
                    mode = query.get("mode", ["listening"])[0]
                    with station._lock:
                        station.state_modes.append(mode)
                        payload = station.state(mode)
                    self.reply_json(payload)
                    return
                if parsed.path == "/music/cover":
                    self.reply_bytes(bytes(560 * 560 * 2))
                    return
                if parsed.path == "/music/zones":
                    with station._lock:
                        station.zone_requests += 1
                        payload = {
                            "ok": True,
                            "zones": [
                                {
                                    **zone,
                                    "selected": zone["zone_id"]
                                    == station.selected_zone_id,
                                }
                                for zone in station.zones
                            ],
                            "selected_zone_id": station.selected_zone_id,
                            "selected_zone_name": station.selected_zone_name(),
                        }
                    self.reply_json(payload)
                    return
                if parsed.path == "/music/audio":
                    with station._lock:
                        station.audio_requests += 1
                    self.reply_json({"ok": False, "error": "unexpected local audio"}, 500)
                    return
                self.reply_json({"ok": False, "error": "not found"}, 404)

            def do_POST(self) -> None:  # noqa: N802 — BaseHTTPRequestHandler API
                parsed = urlsplit(self.path)
                length = int(self.headers.get("Content-Length", "0"))
                raw = self.rfile.read(length)
                body = json.loads(raw.decode("utf-8"))
                if parsed.path == "/music/zone":
                    with station._lock:
                        station.zone_posts.append(body)
                        requested = str(body.get("zone_id") or "")
                        match = next(
                            (zone for zone in station.zones if zone["zone_id"] == requested),
                            None,
                        )
                        if match is None:
                            payload = {
                                "ok": False,
                                "error": f"Roon zone unavailable: {requested}",
                            }
                        else:
                            station.selected_zone_id = match["zone_id"]
                            payload = {
                                "ok": True,
                                "selected_zone_id": match["zone_id"],
                                "selected_zone_name": match["display_name"],
                                "state": station.state("roon"),
                            }
                    self.reply_json(payload, 200 if payload.get("ok") else 400)
                    return
                if parsed.path != "/music/control":
                    self.reply_json({"ok": False, "error": "not found"}, 404)
                    return
                with station._lock:
                    station.controls.append(body)
                    payload = station.control(body)
                # Match station_server.py: failed controls are HTTP 400 with
                # the error JSON; the device still reads that body.
                self.reply_json(payload, 200 if payload.get("ok") else 400)

        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()

    @property
    def port(self) -> int:
        return int(self.server.server_address[1])

    def close(self) -> None:
        self.server.shutdown()
        self.server.server_close()
        self.thread.join(timeout=5)

    def set_scenario(self, scenario: str) -> None:
        with self._lock:
            self.scenario = scenario
            if scenario == "roon":
                self.roon_playing = True

    def count_state(self, mode: str) -> int:
        with self._lock:
            return self.state_modes.count(mode)

    def selected_zone_name(self) -> str:
        with self._lock:
            for zone in self.zones:
                if zone["zone_id"] == self.selected_zone_id:
                    return str(zone["display_name"])
            return ZONE

    def base_state(self, mode: str) -> dict[str, object]:
        return {
            "ok": True,
            "mode": mode,
            "source": "none",
            "state": "stopped",
            "should_play": False,
            "track_id": "",
            "playback": {"target": "external", "engine": "roon", "audio_ready": False},
            "title": "",
            "artist": "",
            "album": "",
            "position": 0.0,
            "duration": 0.0,
            "volume": 35,
            "favorite": None,
            "source_label": "",
            "window": None,
            "cover_key": "",
            "cover_paused_key": "",
            "queue": [],
            "index": -1,
            "message": None,
        }

    def listening_state(self) -> dict[str, object]:
        state = self.base_state("listening")
        state.update(
            {
                "source": "listening",
                "state": "paused",
                "track_id": "listening-1",
                "playback": {"target": "tab5", "engine": "local-pcm", "audio_ready": True},
                "title": "Hygge Track",
                "artist": "Listening.im",
                "duration": 180.0,
                "source_label": "Listening.im · Tab5",
                "cover_key": "listening-cover",
                "cover_paused_key": "listening-cover",
                "queue": [{"title": "Hygge Track", "artist": "Listening.im", "duration": 180.0}],
                "index": 0,
            }
        )
        return state

    def state(self, mode: str) -> dict[str, object]:
        if mode != "roon" or self.scenario == "listening":
            return self.listening_state()
        state = self.base_state("roon")
        if self.scenario == "unpaired":
            state.update({"source_label": "Roon", "message": "Roon is not paired"})
            return state
        if self.scenario == "no_zone":
            state.update(
                {"source_label": "Roon", "message": f"Roon zone unavailable: {ZONE}"}
            )
            return state
        if self.scenario == "wrong_source":
            return self.listening_state()
        if self.scenario == "between":
            state.update(
                {
                    "source": "roon",
                    "source_label": f"Roon · {ZONE}",
                    "cover_key": "between-cover",
                    "cover_paused_key": "between-cover",
                    "message": "Between tracks",
                }
            )
            return state
        state.update(
            {
                "source": "roon",
                "state": "playing" if self.roon_playing else "paused",
                "should_play": self.roon_playing,
                "track_id": "roon-1",
                "title": "My One and Only Love",
                "artist": "John Coltrane",
                "album": "Ballads",
                "position": 12.0,
                "duration": 240.0,
                "source_label": f"Roon · {self.selected_zone_name()}",
                "cover_key": "roon-cover",
                "cover_paused_key": "roon-cover",
                "queue": [
                    {
                        "title": "My One and Only Love",
                        "artist": "John Coltrane",
                        "duration": 240.0,
                    },
                    {"title": "Next Roon Track", "artist": "Roon", "duration": 200.0},
                ],
                "index": 0,
            }
        )
        return state

    def control(self, body: dict[str, object]) -> dict[str, object]:
        mode = str(body.get("mode", "listening"))
        if mode != "roon":
            return {"ok": True, "state": self.listening_state()}
        if self.scenario == "unpaired":
            return {"ok": False, "error": "Roon is not paired"}
        if self.scenario == "no_zone":
            return {"ok": False, "error": f"Roon zone unavailable: {ZONE}"}
        if self.scenario == "wrong_source":
            return {"ok": True, "state": self.listening_state()}
        if body.get("control") == "playpause" and self.scenario == "roon":
            self.roon_playing = not self.roon_playing
        return {"ok": True, "state": self.state("roon")}


def build_simulator() -> Path:
    source = ROOT / "simulator"
    build = source / "build"
    if not build.exists():
        subprocess.run(
            ["cmake", "--fresh", "-S", str(source), "-B", str(build), "-G", "Ninja"],
            check=True,
        )
    subprocess.run(["cmake", "--build", str(build)], check=True)
    return build / "simulator"


def verify(sim: Path, out: Path, show_log: bool) -> None:
    station = MockStation()
    out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="tab5-roon-nvs-") as temp:
        nvs = Path(temp) / "nvs.toml"
        nvs.write_text(
            "[tab5mediaplayer]\nshelfmember: u8 = 1\nshelfdark: u8 = 0\n",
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
        capture_number = 0

        def capture(label: str) -> None:
            nonlocal capture_number
            path = out / f"roon_{capture_number:02d}_{label}.jpg"
            harness.capture(str(path))
            capture_number += 1
            print(f"captured {path}", flush=True)

        def action(name: str, dwell: float = 1.6) -> None:
            harness.cmd(f"voicecmd {name}")
            time.sleep(dwell)
            harness.settle(1200)

        def tap_logical(x: int, y: int) -> None:
            # Harness coordinates are raw 720x1280 panel pixels. The app's
            # locked landscape viewport maps logical (x,y) to (y,1280-x).
            harness.tap(y, 1280 - x)

        def close() -> None:
            action("exit", 1.2)

        try:
            harness.wait_ready()
            harness.imu(["rot90"])
            time.sleep(1.0)
            harness.settle(5000)
            info = harness.info()
            width, height = info["width"], info["height"]
            assert (width, height) == (720, 1280), (width, height)
            time.sleep(2.0)

            # Benben MUSIC is rejected before navigation and never polls the
            # Hygge timetable-backed listening source. Transport without an
            # active Roon surface is ignored for the same reason.
            action("playpause")
            assert not station.controls
            listening_before = station.count_state("listening")
            action("music")
            capture("benben_music_rejected")
            assert station.count_state("listening") == listening_before

            # The actual top-right menu opens Roon; success carries the pinned
            # zone and external-zone metadata, with no local audio request.
            tap_logical(1234, 46)
            time.sleep(0.4)
            capture("benben_menu")
            tap_logical(1060, 150)
            time.sleep(2.2)
            assert station.count_state("roon") > 0, "Roon menu row did not open MusicScreen"
            capture("roon_playing")
            action("playpause")
            capture("roon_paused")
            assert station.controls[-1]["mode"] == "roon"
            close()

            # Runtime zone picker: Benben's persona menu opens the live zone
            # list, selecting a zone posts only its zone_id, and the Roon
            # screen shows the selected zone transiently on entry.
            tap_logical(1234, 46)
            time.sleep(0.4)
            tap_logical(1060, 222)
            time.sleep(1.0)
            harness.settle(600)
            capture("roon_zone_picker")
            tap_logical(1066, 243)
            time.sleep(1.2)
            harness.settle(800)
            capture("roon_zone_selected")
            assert station.zone_posts, "zone picker did not POST /music/zone"
            assert station.zone_posts[-1]["zone_id"] == "zone-symphony", station.zone_posts[-1]
            tap_logical(1234, 46)
            time.sleep(0.4)
            tap_logical(1060, 150)
            time.sleep(1.8)
            capture("roon_symphony_entry")
            assert station.state("roon")["source_label"] == "Roon · Symphony Desktop"
            close()

            # hifi is only an action-level compatibility input; it still
            # produces roon requests. MUSIC is rejected without closing Roon.
            roon_before = station.count_state("roon")
            action("hifi", 2.0)
            assert station.count_state("roon") > roon_before
            close()
            action("roon", 2.0)
            listening_before = station.count_state("listening")
            action("music")
            capture("roon_survives_music")
            assert station.count_state("listening") == listening_before
            action("next")
            assert station.controls[-1] == {
                "control": "next",
                "mode": "roon",
                "theme": "light",
            }
            close()

            for scenario, label in (
                ("between", "between_tracks"),
                ("unpaired", "unpaired"),
                ("no_zone", "zone_unavailable"),
                ("wrong_source", "wrong_source_rejected"),
            ):
                station.set_scenario(scenario)
                action("roon", 2.0)
                capture(label)
                if scenario in ("unpaired", "no_zone"):
                    action("playpause")
                    capture(f"{label}_control_error")
                    assert station.controls[-1]["mode"] == "roon"
                close()

            # Switch to Hygge through the real chooser. Her Music remains
            # listening-only and her ROON command cannot open a Roon screen.
            action("avatar", 0.6)
            tap_logical(850, 380)
            time.sleep(3.0)
            station.set_scenario("listening")
            listening_before = station.count_state("listening")
            action("music", 2.0)
            assert station.count_state("listening") > listening_before
            capture("hygge_listening")
            action("playpause")
            assert station.controls[-1]["mode"] == "listening"
            close()
            roon_before = station.count_state("roon")
            action("roon")
            capture("hygge_roon_rejected")
            assert station.count_state("roon") == roon_before

            assert station.audio_requests == 0, "Roon opened local Tab5 audio"
            assert station.zone_requests > 0, "zone picker never fetched /music/zones"
            assert station.selected_zone_id == "zone-symphony"
            assert set(station.state_modes) == {"roon", "listening"}
            assert station.controls, "no voice transport reached the mock"
            for control in station.controls:
                assert control["mode"] in ("roon", "listening"), control
                assert control["mode"] != "hifi", control
            print(
                "PASS: menu + roon voice (+ hifi action compat) + transport + "
                "source/zone errors; "
                f"{capture_number} captures, {len(station.controls)} controls, no local audio",
                flush=True,
            )
        finally:
            harness.quit()
            link.close()
            station.close()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sim", type=Path, help="existing simulator binary (skips build)")
    parser.add_argument("--out", type=Path, default=ROOT / "captures" / "roon")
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
