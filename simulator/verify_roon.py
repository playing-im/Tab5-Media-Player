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
import hashlib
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


def _quote_poster_bytes() -> bytes:
    """A visible two-band RGB565 poster for the loopback mock.

    All-zero bytes decode as a black frame, which makes the voice progress
    bar look as if it replaced the quote content; the mock must keep a visible
    picture behind the overlaid bar.
    """
    def rgb565_le(r: int, g: int, b: int) -> bytes:
        value = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)
        return bytes((value & 0xFF, value >> 8))

    row_top = rgb565_le(58, 66, 78) * 1280
    row_bottom = rgb565_le(74, 58, 44) * 1280
    return row_top * 432 + row_bottom * 288


_QUOTE_POSTER = _quote_poster_bytes()


class MockStation:
    def __init__(self, *, quote_delay: float = 0.0) -> None:
        self._lock = threading.RLock()
        self.quote_delay = quote_delay
        self.quote_random_day = "12-22"
        self.quote_paths: list[str] = []
        self.quote_voice_delay = 0.0
        self.quote_voice_paths: list[str] = []
        self.quote_voice_status_paths: list[str] = []
        self.quote_voice_started = 0.0
        self.roon_delay = 0.0
        self.scenario = "roon"
        self.roon_playing = True
        self.state_requests: list[tuple[str, str]] = []
        self.controls: list[dict[str, object]] = []
        self.zone_posts: list[dict[str, object]] = []
        self.zone_requests = 0
        # Each avatar has its own zone (the host keeps them apart): the
        # picker sends the member it belongs to.
        self.zone_request_members: list[str] = []
        self.audio_requests = 0
        self.zones = [
            {"zone_id": "zone-bearblack", "display_name": ZONE, "state": "playing"},
            {
                "zone_id": "zone-symphony",
                "display_name": "Symphony Desktop",
                "state": "paused",
            },
        ]
        # Each avatar has its own zone — the picker names the member, and
        # the host keeps the two apart.
        self.selected_zone_ids: dict[str, str] = {
            "hygge": "zone-bearblack",
            "benben": "zone-bearblack",
        }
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
                            "local": [
                                {
                                    "id": "local-demo",
                                    "title": "Local Demo",
                                    "kind": "movie",
                                    "author": "Infuse",
                                }
                            ],
                            "stories": [
                                {
                                    "id": "story-demo",
                                    "title": "Story Demo",
                                    "page_count": 4,
                                }
                            ],
                        }
                    )
                    return
                if parsed.path == "/poster":
                    width = int(query.get("w", ["160"])[0])
                    height = int(query.get("h", ["90"])[0])
                    self.reply_bytes(bytes(width * height * 2))
                    return
                if parsed.path == "/quote/random":
                    exclude = query.get("exclude", [""])[0]
                    with station._lock:
                        station.quote_paths.append(self.path)
                    day = station.quote_random_day
                    if day == exclude:
                        day = "12-23"
                    self.reply_json({"ok": True, "day": day})
                    return
                if parsed.path == "/quote":
                    with station._lock:
                        station.quote_paths.append(self.path)
                    if station.quote_delay > 0:
                        time.sleep(station.quote_delay)
                    self.reply_bytes(_QUOTE_POSTER)
                    return
                if parsed.path == "/quote/layout":
                    with station._lock:
                        station.quote_paths.append(self.path)
                    day = query.get("day", ["12-21"])[0]
                    self.reply_json({"slot": {"x": 20, "y": 20, "w": 32, "h": 32}, "day": day})
                    return
                if parsed.path == "/quote/voice/status":
                    with station._lock:
                        station.quote_voice_status_paths.append(self.path)
                        if station.quote_voice_started <= 0:
                            station.quote_voice_started = time.monotonic()
                        elapsed = time.monotonic() - station.quote_voice_started
                    if elapsed < 0.7:
                        stage = "text"
                        progress = min(40, 10 + int(elapsed * 30))
                    elif elapsed < 1.5:
                        stage = "voice"
                        progress = min(92, 50 + int((elapsed - 0.7) * 30))
                    else:
                        stage = "ready"
                        progress = 100
                    self.reply_json(
                        {
                            "ok": True,
                            "stage": stage,
                            "progress": progress,
                            "text_cached": False,
                            "voice_cached": False,
                            "ready": stage == "ready",
                        }
                    )
                    return
                if parsed.path == "/quote/voice":
                    with station._lock:
                        station.quote_voice_paths.append(self.path)
                    if station.quote_voice_delay > 0:
                        time.sleep(station.quote_voice_delay)
                    data = bytes(4800)
                    self.send_response(200)
                    self.send_header("Content-Type", "application/octet-stream")
                    self.send_header("Content-Length", str(len(data)))
                    self.send_header("X-Sample-Rate", "48000")
                    self.send_header("X-Channels", "2")
                    self.send_header("X-Bits", "16")
                    self.end_headers()
                    self.wfile.write(data)
                    with station._lock:
                        station.quote_voice_started = 0.0
                    return
                if parsed.path == "/music/state":
                    mode = query.get("mode", ["listening"])[0]
                    member = query.get("member", ["hygge"])[0]
                    if mode == "roon" and station.roon_delay > 0:
                        time.sleep(station.roon_delay)
                    with station._lock:
                        station.state_requests.append((mode, member))
                        payload = station.state(mode, member)
                    self.reply_json(payload)
                    return
                if parsed.path == "/music/cover":
                    self.reply_bytes(bytes(560 * 560 * 2))
                    return
                if parsed.path == "/music/zones":
                    member = query.get("member", ["hygge"])[0]
                    with station._lock:
                        station.zone_requests += 1
                        station.zone_request_members.append(member)
                        selected_id = station.selected_zone_id(member)
                        payload = {
                            "ok": True,
                            "zones": [
                                {
                                    **zone,
                                    "selected": zone["zone_id"] == selected_id,
                                }
                                for zone in station.zones
                            ],
                            "selected_zone_id": selected_id,
                            "selected_zone_name": station.selected_zone_name(member),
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
                    member = str(body.get("member") or "hygge")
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
                            station.selected_zone_ids[member] = match["zone_id"]
                            payload = {
                                "ok": True,
                                "selected_zone_id": match["zone_id"],
                                "selected_zone_name": match["display_name"],
                                "member": member,
                                "state": station.state("roon", member),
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

    def count_state(self, mode: str, member: str | None = None) -> int:
        with self._lock:
            return sum(
                1
                for requested_mode, requested_member in self.state_requests
                if requested_mode == mode
                and (member is None or requested_member == member)
            )

    def selected_zone_id(self, member: str = "hygge") -> str:
        with self._lock:
            return self.selected_zone_ids.get(member, "zone-bearblack")

    def selected_zone_name(self, member: str = "hygge") -> str:
        wanted = self.selected_zone_id(member)
        with self._lock:
            for zone in self.zones:
                if zone["zone_id"] == wanted:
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

    def listening_state(self, member: str = "hygge") -> dict[str, object]:
        member = member if member in ("hygge", "benben") else "hygge"
        title = "Benben Track" if member == "benben" else "Hygge Track"
        artist = "Benben Listening.im" if member == "benben" else "Listening.im"
        state = self.base_state("listening")
        state.update(
            {
                "source": "listening",
                "state": "paused",
                "track_id": f"listening-{member}",
                "playback": {"target": "tab5", "engine": "local-pcm", "audio_ready": True},
                "title": title,
                "artist": artist,
                "duration": 180.0,
                "source_label": f"Listening.im · {member.title()}",
                "cover_key": "listening-cover",
                "cover_paused_key": "listening-cover",
                "queue": [{"title": title, "artist": artist, "duration": 180.0}],
                "index": 0,
            }
        )
        return state

    def state(self, mode: str, member: str = "hygge") -> dict[str, object]:
        if mode != "roon" or self.scenario == "listening":
            return self.listening_state(member)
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
            return self.listening_state(member)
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
        roon_queue = [
            {
                "title": "My One and Only Love",
                "artist": "John Coltrane",
                "duration": 240.0,
            },
            {"title": "Next Roon Track", "artist": "Roon", "duration": 200.0},
        ]
        if self.selected_zone_id(member) != "zone-bearblack":
            roon_queue.append(
                {"title": "Symphony Roon Track", "artist": "Roon", "duration": 210.0}
            )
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
                "source_label": f"Roon · {self.selected_zone_name(member)}",
                "cover_key": "roon-cover",
                "cover_paused_key": "roon-cover",
                "queue": roon_queue,
                "index": 0,
            }
        )
        return state

    def control(self, body: dict[str, object]) -> dict[str, object]:
        mode = str(body.get("mode", "listening"))
        member = str(body.get("member", "hygge"))
        if mode != "roon":
            return {"ok": True, "state": self.listening_state(member)}
        if self.scenario == "unpaired":
            return {"ok": False, "error": "Roon is not paired"}
        if self.scenario == "no_zone":
            return {"ok": False, "error": f"Roon zone unavailable: {ZONE}"}
        if self.scenario == "wrong_source":
            return {"ok": True, "state": self.listening_state(member)}
        if body.get("control") == "playpause" and self.scenario == "roon":
            self.roon_playing = not self.roon_playing
        return {"ok": True, "state": self.state("roon", member)}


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

            # Left-top hierarchy: Music - Video - Reading. Video merges
            # YouTube and Local under one menu; Reading opens the story shelf.
            capture("shelf_tabs")
            tap_logical(54, 46)
            time.sleep(0.6)
            capture("music_menu")
            tap_logical(600, 360)
            time.sleep(0.3)
            tap_logical(153, 46)
            time.sleep(0.6)
            capture("video_menu")
            tap_logical(216, 227)
            time.sleep(1.5)
            capture("local_tab")
            tap_logical(153, 46)
            time.sleep(0.5)
            tap_logical(216, 155)
            time.sleep(1.5)
            capture("youtube_tab")
            tap_logical(269, 46)
            time.sleep(1.5)
            capture("reading_tab")
            tap_logical(153, 46)
            time.sleep(0.5)
            tap_logical(216, 155)
            time.sleep(1.0)

            # Benben can use Listening.im from the Music menu; the station
            # receives member=benben so it returns Benben's own timetable.
            tap_logical(54, 46)
            time.sleep(0.5)
            tap_logical(216, 155)
            time.sleep(2.2)
            assert station.count_state("listening", "benben") > 0
            capture("benben_listening")
            close()

            # Benben's avatar menu has Zone (not Roon Zone), and the picker
            # posts the zone AND the avatar it belongs to; restore BearBlack.
            tap_logical(1234, 46)
            time.sleep(0.5)
            capture("benben_avatar_menu")
            # Backlog added one persona-menu row above Zone.
            tap_logical(1060, 384)
            time.sleep(1.0)
            harness.settle(600)
            capture("benben_zone_picker")
            assert station.zone_requests > 0, "zone picker did not fetch /music/zones"
            assert station.zone_request_members[-1] == "benben", station.zone_request_members
            roon_states_before = station.count_state("roon", "benben")
            tap_logical(1066, 243)
            time.sleep(1.2)
            assert station.zone_posts[-1]["zone_id"] == "zone-symphony", station.zone_posts[-1]
            assert station.zone_posts[-1]["member"] == "benben", station.zone_posts[-1]
            # Benben's own zone moved; Hygge's did not (each avatar has one).
            assert station.selected_zone_id("benben") == "zone-symphony"
            assert station.selected_zone_id("hygge") == "zone-bearblack"
            for _ in range(30):
                if station.count_state("roon", "benben") > roon_states_before:
                    break
                time.sleep(0.2)
            else:
                raise AssertionError("zone switch did not refresh the Music counts")
            time.sleep(0.6)
            capture("benben_shelf_zone_symphony")
            tap_logical(1234, 46)
            time.sleep(0.5)
            tap_logical(1060, 384)
            time.sleep(1.0)
            roon_states_before = station.count_state("roon", "benben")
            tap_logical(1066, 171)
            time.sleep(1.2)
            assert station.zone_posts[-1]["zone_id"] == "zone-bearblack", station.zone_posts[-1]
            assert station.zone_posts[-1]["member"] == "benben", station.zone_posts[-1]
            assert station.selected_zone_id("benben") == "zone-bearblack"
            for _ in range(30):
                if station.count_state("roon", "benben") > roon_states_before:
                    break
                time.sleep(0.2)
            else:
                raise AssertionError("restoring the zone did not refresh the Music counts")
            time.sleep(0.6)
            capture("benben_shelf_zone_restored")

            # Benben Roon puts playback left and queue right, with the avatar
            # accent (sky blue) and the selected zone transiently on entry. Delay
            # the first Roon state so the Roon loading animation is visible
            # and changing across frames.
            station.roon_delay = 2.0
            roon_states_before = station.count_state("roon", "benben")
            tap_logical(54, 46)
            time.sleep(0.5)
            tap_logical(216, 227)
            loading_paths = []
            for label in (
                "roon_loading_0",
                "roon_loading_1",
                "roon_loading_2",
            ):
                time.sleep(0.35)
                capture(label)
                loading_paths.append(out / f"roon_{capture_number - 1:02d}_{label}.jpg")
            for _ in range(40):
                if station.count_state("roon", "benben") > roon_states_before:
                    break
                time.sleep(0.1)
            else:
                raise AssertionError("Roon state request did not complete")
            station.roon_delay = 0.0
            hashes = [hashlib.sha256(path.read_bytes()).hexdigest() for path in loading_paths]
            assert len(set(hashes)) >= 2, f"Roon loading animation did not change: {hashes}"
            time.sleep(1.6)
            assert station.count_state("roon", "benben") > roon_states_before
            capture("benben_roon")
            action("playpause")
            capture("benben_roon_paused")
            assert station.controls[-1]["mode"] == "roon"
            assert station.controls[-1]["member"] == "benben"
            close()

            # hifi is only an action-level compatibility input; it still
            # produces roon requests. Both Music and Roon voice actions work
            # for Benben now.
            roon_before = station.count_state("roon", "benben")
            action("hifi", 2.0)
            assert station.count_state("roon", "benben") > roon_before
            close()
            action("roon", 2.0)
            action("next")
            assert station.controls[-1] == {
                "control": "next",
                "mode": "roon",
                "theme": "light",
                "member": "benben",
            }
            close()
            listening_before = station.count_state("listening", "benben")
            action("music", 2.0)
            assert station.count_state("listening", "benben") > listening_before
            capture("benben_music_voice")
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

            # Switch to Hygge through the real chooser. Tab5 now supports both
            # Listening.im and Roon for Hygge too, with member=hygge.
            action("avatar", 0.6)
            tap_logical(850, 380)
            time.sleep(3.0)
            station.set_scenario("listening")
            tap_logical(54, 46)
            time.sleep(0.5)
            tap_logical(216, 155)
            time.sleep(2.2)
            assert station.count_state("listening", "hygge") > 0
            capture("hygge_listening")
            action("playpause")
            assert station.controls[-1]["mode"] == "listening"
            assert station.controls[-1]["member"] == "hygge"
            close()
            station.set_scenario("roon")
            tap_logical(54, 46)
            time.sleep(0.5)
            tap_logical(216, 227)
            time.sleep(2.2)
            assert station.count_state("roon", "hygge") > 0
            capture("hygge_roon")
            close()

            # Hygge's avatar menu also exposes Zone; the picker is shared.
            zone_requests_before = station.zone_requests
            tap_logical(1234, 46)
            time.sleep(0.5)
            capture("hygge_avatar_menu")
            # Backlog is Benben-only, so Hygge's Zone keeps the old row.
            tap_logical(1060, 294)
            time.sleep(1.0)
            capture("hygge_zone_picker")
            assert station.zone_requests > zone_requests_before
            assert station.zone_request_members[-1] == "hygge", station.zone_request_members
            tap_logical(600, 360)
            time.sleep(0.3)

            assert station.audio_requests == 0, "Roon opened local Tab5 audio"
            assert station.zone_requests > 0, "zone picker never fetched /music/zones"
            assert station.selected_zone_id("hygge") == "zone-bearblack"
            assert station.count_state("listening", "benben") > 0
            assert station.count_state("roon", "benben") > 0
            assert station.count_state("listening", "hygge") > 0
            assert station.count_state("roon", "hygge") > 0
            assert station.controls, "no voice transport reached the mock"
            for control in station.controls:
                assert control["mode"] in ("roon", "listening"), control
                assert control["member"] in ("benben", "hygge"), control
                assert control["mode"] != "hifi", control
            print(
                "PASS: Music-Video-Reading hierarchy + both personas' listening/Roon + "
                "Zone menu + hifi compat + source/zone errors; "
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
