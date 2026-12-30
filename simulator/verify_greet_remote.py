#!/usr/bin/env python3
"""Exercise Tab5 remote greeting routes (/greet/play, /greet/stop, /greet/status)
and Hidden/no-inset landscape LiveStreamScreen against the real simulator.

Run through the flake:

    nix develop -c python3 simulator/verify_greet_remote.py

Uses a loopback mock station for shelf data, a temp NVS file with Wi-Fi enabled
and a saved SSID, and real T5M1 MJPEG/PCM streams from tab5/feed/stream_server.py
(serve_once / StreamConfig) — or greet_play.py when run inside a thinking tree —
plus HTTP /screen.jpg pixel checks on the captured framebuffer.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import threading
import time
from urllib.error import HTTPError, URLError
from urllib.request import Request, urlopen

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "esp-devkit" / "tools" / "harness"))
from harness import Harness, HarnessError, SimLink  # noqa: E402
from verify_roon import MockStation, build_simulator  # noqa: E402

BASE = "http://127.0.0.1:5089"
FEED_DIR = ROOT.parent / "feed"
GREET_PLAY_PY = FEED_DIR.parent / "scripts" / "greet_play.py"

if FEED_DIR.is_dir():
    sys.path.insert(0, str(FEED_DIR))
    from stream_server import StreamConfig, serve_once  # noqa: E402
else:  # pragma: no cover - standalone checkout without thinking layout
    StreamConfig = None
    serve_once = None


# ── HTTP helpers ────────────────────────────────────────────────────────────

def http_json(path: str, payload: dict | None = None, method: str | None = None,
              raw: bytes | None = None, headers: dict | None = None,
              timeout: float = 5.0) -> tuple[int, dict]:
    data = raw if raw is not None else (None if payload is None else json.dumps(payload).encode())
    hdrs = {"Content-Type": "application/json"}
    if headers:
        hdrs.update(headers)
    request = Request(BASE + path, data=data, method=method or ("POST" if data is not None else "GET"),
                      headers=hdrs)
    try:
        with urlopen(request, timeout=timeout) as response:
            body = response.read()
            return response.status, json.loads(body) if body else {}
    except HTTPError as error:
        body = error.read()
        try:
            return error.code, json.loads(body) if body else {}
        except ValueError:
            return error.code, {"raw": body.decode(errors="replace")}


def http_jpg(path: str = "/screen.jpg?quality=95") -> bytes:
    with urlopen(BASE + path, timeout=8) as response:
        assert response.status == 200, response.status
        return response.read()


def raw_http(request_bytes: bytes, source_ip: str | None = None,
             timeout: float = 5.0) -> tuple[int, dict]:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.settimeout(timeout)
        if source_ip:
            sock.bind((source_ip, 0))
        sock.connect(("127.0.0.1", 5089))
        sock.sendall(request_bytes)
        try:
            sock.shutdown(socket.SHUT_WR)
        except OSError:
            pass
        chunks = bytearray()
        while True:
            part = sock.recv(4096)
            if not part:
                break
            chunks.extend(part)
    head, _, body = bytes(chunks).partition(b"\r\n\r\n")
    status = int(head.split(b" ", 2)[1])
    try:
        parsed = json.loads(body) if body else {}
    except ValueError:
        parsed = {"raw": body.decode(errors="replace")}
    return status, parsed


def post_raw_body(path: str, body: bytes, extra_headers: str = "") -> tuple[int, dict]:
    req = (
        f"POST {path} HTTP/1.1\r\n"
        "Host: 127.0.0.1:5089\r\n"
        "Content-Type: application/json\r\n"
        f"Content-Length: {len(body)}\r\n"
        "Connection: close\r\n"
        f"{extra_headers}\r\n"
    ).encode("ascii") + body
    return raw_http(req)


# ── Pixel helpers (ffmpeg decodes JPEG; raw panel 720x1280 rotated CW -> 1280x720) ──

def decode_rgb(jpg: bytes, rotate_cw: bool = False) -> bytes:
    cmd = ["ffmpeg", "-v", "error", "-i", "pipe:0"]
    if rotate_cw:
        cmd += ["-vf", "transpose=1"]
    cmd += ["-f", "rawvideo", "-pix_fmt", "rgb24", "pipe:1"]
    raw = subprocess.check_output(cmd, input=jpg, timeout=20)
    expected = 1280 * 720 * 3
    assert len(raw) == expected, (len(raw), expected)
    return raw


def save_landscape(jpg: bytes, raw_path: Path, landscape_path: Path) -> None:
    raw_path.write_bytes(jpg)
    subprocess.run(
        ["ffmpeg", "-y", "-v", "error", "-i", str(raw_path), "-vf", "transpose=1",
         "-q:v", "2", str(landscape_path)],
        check=True, timeout=20,
    )


def mean_diff(a: bytes, b: bytes) -> float:
    assert len(a) == len(b)
    xs = a[::37]
    ys = b[::37]
    return sum(abs(x - y) for x, y in zip(xs, ys)) / len(xs)


def close_fraction(a: bytes, b: bytes, tol: int = 8) -> float:
    xs = a[::37]
    ys = b[::37]
    return sum(1 for x, y in zip(xs, ys) if abs(x - y) <= tol) / len(xs)


def box_avg(buf: bytes, width: int, x0: int, y0: int, x1: int, y1: int) -> tuple[float, float, float]:
    r = g = b = 0
    count = 0
    for y in range(y0, y1):
        row = memoryview(buf)[(y * width + x0) * 3:(y * width + x1) * 3]
        r += sum(row[0::3])
        g += sum(row[1::3])
        b += sum(row[2::3])
        count += (x1 - x0)
    return (r / count, g / count, b / count)


def blue_span_1d(buf: bytes, width: int, fixed: int, along_x: bool) -> tuple[int, int]:
    lo, hi = -1, -1
    for pos in range(1280 if along_x else 720):
        x, y = (pos, fixed) if along_x else (fixed, pos)
        off = (y * width + x) * 3
        r, g, b = buf[off], buf[off + 1], buf[off + 2]
        if b > 140 and r < 90 and g < 90:
            if lo < 0:
                lo = pos
            hi = pos
    return lo, hi


def assert_landscape_full_frame(jpg: bytes, label: str) -> None:
    """Raw capture rotated CW is 1280x720 with red TL, green BR, blue square centre,
    gray background covering even the would-be 80 px top/bottom bar bands."""
    buf = decode_rgb(jpg, rotate_cw=True)
    tl = box_avg(buf, 1280, 20, 15, 160, 120)
    br = box_avg(buf, 1280, 1120, 595, 1260, 705)
    top_band = box_avg(buf, 1280, 400, 2, 520, 72)
    bottom_band = box_avg(buf, 1280, 400, 648, 520, 718)
    assert tl[0] > 170 and tl[1] < 70 and tl[2] < 70, (label, "top-left red", tl)
    assert br[1] > 170 and br[0] < 70 and br[2] < 70, (label, "bottom-right green", br)
    for name, band in (("top 80px band", top_band), ("bottom 80px band", bottom_band)):
        assert 42 < band[0] < 92 and abs(band[0] - band[2]) < 16, (
            label, name, "expected gray video content, got bar/black", band,
        )

    x0, x1 = blue_span_1d(buf, 1280, 360, True)
    y0, y1 = blue_span_1d(buf, 1280, 640, False)
    bw, bh = x1 - x0 + 1, y1 - y0 + 1
    assert abs(bw - 160) <= 12 and abs(bh - 160) <= 12, (label, "blue box size", bw, bh)
    assert abs((x0 + x1) / 2 - 639.5) <= 12 and abs((y0 + y1) / 2 - 359.5) <= 12, (
        label, "blue box centre", (x0 + x1) / 2, (y0 + y1) / 2,
    )
    print(f"  [{label}] full-frame landscape OK: blue box {bw}x{bh} at centre "
          f"({(x0+x1)/2:.1f},{(y0+y1)/2:.1f}), top_band={tuple(round(v,1) for v in top_band)}, "
          f"bottom_band={tuple(round(v,1) for v in bottom_band)}", flush=True)


# ── Stream runner (real stream_server.py MediaSession) ──────────────────────

def make_clip(path: Path, duration: float = 60.0) -> None:
    filter_complex = (
        "[0:v]drawbox=x=0:y=0:w=180:h=140:color=0xFF0000@1:t=fill,"
        "drawbox=x=1100:y=580:w=180:h=140:color=0x00FF00@1:t=fill,"
        "drawbox=x=560:y=280:w=160:h=160:color=0x0000FF@1:t=fill[bg];"
        "[bg][1:v]overlay=x='mod(t*240\\,1100)':y=210:shortest=0[v]"
    )
    subprocess.run(
        [
            "ffmpeg", "-y", "-v", "error",
            "-f", "lavfi", "-i", f"color=c=0x404040:s=1280x720:r=15:d={duration}",
            "-f", "lavfi", "-i", f"color=c=white:s=100x24:r=15:d={duration}",
            "-f", "lavfi", "-i", f"sine=frequency=660:sample_rate=48000:d={duration}",
            "-filter_complex", filter_complex,
            "-map", "[v]", "-map", "2:a",
            "-c:v", "libx264", "-preset", "veryfast", "-tune", "zerolatency",
            "-pix_fmt", "yuv420p", "-c:a", "aac", "-b:a", "128k", "-t", str(duration),
            str(path),
        ],
        check=True, timeout=60,
    )


class StreamRunner:
    def __init__(self, clip: Path, duration: float | None = None, audio: bool = False,
                 gain: float = 0.12, fit: str = "pad") -> None:
        assert StreamConfig is not None and serve_once is not None, "tab5/feed missing"
        self.error: BaseException | None = None
        self.thread: threading.Thread | None = None
        self.allow_disconnect = False
        vf_override = None
        if fit == "blurred":
            from image_fit import fit_filter
            vf_override = fit_filter(1280, 720, suffix="fps=15,format=yuvj420p")
        self.config = StreamConfig(
            source=str(clip),
            width=1280,
            height=720,
            fps=15,
            video_fps=15,
            video_quality=8,
            audio=audio,
            audio_gain=gain,
            duration_s=duration,
            loop=False,
            video_filter_override=vf_override,
        )

    def __enter__(self) -> "StreamRunner":
        def run() -> None:
            try:
                serve_once(self.config, bind="127.0.0.1", port=5088,
                           connect="127.0.0.1", connect_wait_s=12.0)
            except Exception as exc:  # recorded for assertion in caller
                self.error = exc

        self.thread = threading.Thread(target=run, daemon=True)
        self.thread.start()
        return self

    def __exit__(self, exc_type, exc, tb) -> None:
        if self.thread is not None:
            self.thread.join(timeout=15)
            assert not self.thread.is_alive(), "stream_server serve_once thread did not exit"
        if exc_type is None and self.error is not None:
            # Device closed TCP on intentional stop/touch/preemption; host ffmpeg
            # teardown can surface as socket OSError or partial-JPEG RuntimeError.
            # Tests with allow_disconnect=True also assert device greet reason.
            if self.allow_disconnect and isinstance(self.error, (OSError, RuntimeError)):
                print(f"  (expected peer-close error on stop: {self.error})", flush=True)
                return
            raise AssertionError(f"stream_server failed: {self.error}")


# ── Polling helpers ─────────────────────────────────────────────────────────

def wait_until(predicate, timeout: float, interval: float = 0.1, what: str = "condition"):
    deadline = time.monotonic() + timeout
    last = None
    while time.monotonic() < deadline:
        last = predicate()
        if last:
            return last
        time.sleep(interval)
    raise AssertionError(f"timed out after {timeout}s waiting for {what} (last={last!r})")


def greet_status() -> dict:
    code, body = http_json("/greet/status")
    assert code == 200 and body.get("ok") is True, (code, body)
    return body["greet"]


def stats() -> dict:
    code, body = http_json("/stats")
    assert code == 200, (code, body)
    return body


def wait_greet_idle(timeout: float = 8.0) -> dict:
    return wait_until(
        lambda: (s := greet_status())["state"] == "idle" and s,
        timeout=timeout, interval=0.15, what="greet state idle",
    )


def tcp_can_connect(host: str = "127.0.0.1", port: int = 5088, timeout: float = 0.5) -> bool:
    try:
        with socket.create_connection((host, port), timeout=timeout):
            return True
    except OSError:
        return False


def assert_port_closed_5088() -> None:
    assert not tcp_can_connect(), "TCP :5088 still accepting connections after greeting exit"


def open_greeting(kind: str = "manual", request_id: str = "") -> dict:
    payload: dict = {"kind": kind}
    if request_id:
        payload["request_id"] = request_id
    code, body = http_json("/greet/play", payload)
    assert code == 200 and body.get("ok") is True, (code, body)
    return body


# ── Test sections ───────────────────────────────────────────────────────────

def verify_routes_and_guards() -> None:
    print("[1] methods, strict JSON, body limit, allowlist 403", flush=True)
    s = greet_status()
    assert s["state"] == "idle" and s["port"] == 5088 and s["screen_listening"] is False, s
    assert stats()["greet"]["state"] == "idle"

    for path, method in (
        ("/greet/play", "GET"), ("/greet/play", "PUT"), ("/greet/play", "DELETE"),
        ("/greet/stop", "GET"), ("/greet/stop", "PUT"), ("/greet/status", "POST"),
        ("/greet/status", "PUT"),
    ):
        code, body = http_json(path, {} if method != "GET" else None, method=method)
        assert code == 405 and body.get("ok") is False, (path, method, code, body)

    # Non-allowlisted peer (this Mac's LAN IP as source, not 127.0.0.1 loopback and
    # not TAB5_STATION_HOST=127.0.0.1) gets 403 on writes and 200 on read-only status.
    lan_ip = local_non_loopback_ip()
    if lan_ip is not None:
        for path in ("/greet/play", "/greet/stop"):
            body_bytes = b"{}"
            req = (
                f"POST {path} HTTP/1.1\r\nHost: x\r\nContent-Type: application/json\r\n"
                f"Content-Length: {len(body_bytes)}\r\nConnection: close\r\n\r\n"
            ).encode() + body_bytes
            code, body = raw_http(req, source_ip=lan_ip)
            assert code == 403 and body.get("ok") is False, (path, lan_ip, code, body)
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
            sock.bind((lan_ip, 0))
            sock.settimeout(3)
            sock.connect(("127.0.0.1", 5089))
            sock.sendall(b"GET /greet/status HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n")
            data = sock.recv(4096)
        assert b" 200 " in data.split(b"\r\n", 1)[0], data[:80]
        print(f"  allowlist verified from non-allowlisted source {lan_ip}: 403 writes / 200 status",
              flush=True)
    else:
        print("  NOTE: no non-loopback LAN source IP available; skipping 403 source test", flush=True)
    assert greet_status()["state"] == "idle"

    bad_cases = [
        b"",
        b"not json",
        b"[1]",
        b'{"kind":"tts"',
        b'{"kind":"tts"} trailing',
        b'{"kind":{"nested":1}}',
        b'{"kind":"face"}',
        b'{"kind":123}',
        b'{"kind":null}',
        b'{"source":"local"}',
        b'{"kind":"manual","extra":1}',
        b'{"request_id":"' + b"a" * 65 + b'"}',
        b'{"request_id":123}',
        b'{"request_id":"a\\u0000b"}',
        b'{"kind":"tts"}\x0b',
    ]
    for raw in bad_cases:
        code, body = post_raw_body("/greet/play", raw)
        assert code == 400 and body.get("ok") is False, (raw, code, body)

    code, body = raw_http(
        b"POST /greet/play HTTP/1.1\r\nHost: x\r\nContent-Type: text/plain\r\n"
        b"Content-Length: 2\r\nConnection: close\r\n\r\n{}"
    )
    assert code == 400 and body.get("error") == "invalid_content_type", (code, body)

    code, body = raw_http(
        b"POST /greet/play HTTP/1.1\r\nHost: x\r\nContent-Type: application/json\r\n"
        b"Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n2\r\n{}\r\n0\r\n\r\n"
    )
    assert code == 400 and body.get("error") == "unsupported_transfer_encoding", (code, body)

    # Body limit: 2049 bytes -> 413; exact 2048 bytes -> accepted.
    big = b'{"kind":"manual"}' + b" " * (2049 - len(b'{"kind":"manual"}'))
    assert len(big) == 2049
    code, body = post_raw_body("/greet/play", big)
    assert code == 413, (code, body)

    exact = b'{"kind":"manual"}' + b" " * (2048 - len(b'{"kind":"manual"}'))
    assert len(exact) == 2048
    code, body = post_raw_body("/greet/play", exact)
    assert code == 200 and body["greet"]["kind"] == "manual" and body["greet"]["request_id"] == "", (
        code, body,
    )
    code, body = http_json("/greet/stop", {"reason": "speech"})
    assert code == 200 and body["ok"] is True and body["stopped"] is True, (code, body)
    assert wait_greet_idle()["state"] == "idle"

    # /greet/stop bad JSON / unknown field -> 400, and idempotent 200 when idle.
    code, body = post_raw_body("/greet/stop", b'{"unknown":1}')
    assert code == 400, (code, body)
    code, body = http_json("/greet/stop", method="POST", raw=b"")
    assert code == 200 and body["stopped"] is False, (code, body)

    # Content-Type with charset and case variation is accepted; {} defaults kind=manual.
    code, body = http_json(
        "/greet/play", raw=b"{}",
        headers={"Content-Type": "Application/JSON; Charset=UTF-8"},
    )
    assert code == 200 and body["greet"]["kind"] == "manual", (code, body)
    code, body = http_json("/greet/stop", {})
    assert code == 200 and body["stopped"] is True, (code, body)
    wait_greet_idle()

    # Escaped/UTF-8 request_id decodes, echoes valid JSON, and dedupes by exact value.
    rid = 'id-"x"-é'
    code, body = http_json("/greet/play", {"kind": "expression", "request_id": rid})
    assert code == 200 and body.get("already_active") is False, (code, body)
    assert body["greet"]["request_id"] == rid and body["greet"]["kind"] == "expression", body
    code, body = http_json("/greet/play", {"request_id": rid})
    assert code == 200 and body.get("already_active") is True, (code, body)
    assert body["greet"]["request_id"] == rid, body
    code, body = http_json("/greet/stop", {})
    assert code == 200, (code, body)
    wait_greet_idle()
    print("  route/schema/guard checks PASS", flush=True)


def verify_idempotent_open_and_request_id(clip: Path, out: Path) -> None:
    print("[2] idempotent request_id, 409 busy, non-greeting overlap guard", flush=True)
    prior_jpg = http_jpg()
    prior_rgb = decode_rgb(prior_jpg)
    open_greeting("manual", "req-A")
    # Same non-empty request_id -> 200 already_active:true (possibly already playing/opening).
    code, body = http_json("/greet/play", {"kind": "manual", "request_id": "req-A"})
    assert code == 200 and body["already_active"] is True, (code, body)
    # Different request_id -> 409 greet_busy.
    code, body = http_json("/greet/play", {"kind": "tts", "request_id": "req-B"})
    assert code == 409 and body["error"] == "greet_busy", (code, body)
    # Empty request_id also gets 409 while busy.
    code, body = http_json("/greet/play", {"kind": "manual"})
    assert code == 409 and body["error"] == "greet_busy", (code, body)
    code, body = http_json("/greet/stop", {})
    assert code == 200 and body["stopped"] is True
    after = wait_greet_idle()
    assert after["screen_listening"] is False
    assert mean_diff(prior_rgb, decode_rgb(http_jpg())) < 3.0

    # Non-greeting LiveStreamScreen open -> /greet/play gets 409 (not greet session).
    # Reachable from shelf: avatar (top-right) -> Settings -> Live Stream.
    def non_greet_open() -> bool:
        s = greet_status()
        return s["screen_present"] is True and s["screen_listening"] is True and s["state"] == "idle"

    # Avatar popover Settings row is logical (1000,528) -> raw (528,280);
    # Settings left-pane Live Stream row is logical (190,474) -> raw (474,1090).
    # Verified by pixel capture on the landscape-locked shelf (Benben avatar menu).
    non_greet_opened = False
    for attempt in range(3):
        if attempt > 0:
            harness_global.cmd("voicecmd exit")
            time.sleep(1.2)
        harness_global.tap(45, 45)
        time.sleep(1.0)
        harness_global.tap(528, 280)
        time.sleep(1.8)
        harness_global.tap(474, 1090)
        time.sleep(2.0)
        try:
            wait_until(non_greet_open, timeout=4.0, interval=0.2, what="non-greeting LiveStreamScreen")
            non_greet_opened = True
            break
        except AssertionError:
            continue
    assert non_greet_opened, "could not open non-greeting LiveStreamScreen via taps"

    code, body = http_json("/greet/play", {"kind": "tts", "request_id": "over-nongreet"})
    assert code == 409 and body["ok"] is False and body["error"] in (
        "live_stream_busy", "greet_busy",
    ), (code, body)
    assert greet_status()["state"] == "idle", "greeting started over an existing LiveStreamScreen"

    # voicecmd exit pops the non-greeting screen back to the previous screen.
    harness_global.cmd("voicecmd exit")
    time.sleep(1.5)
    wait_until(lambda: greet_status()["screen_present"] is False and not greet_status()["screen_listening"],
               timeout=5.0, what="non-greeting LiveStreamScreen popped")
    print("  idempotency & non-greeting guard PASS", flush=True)


def verify_landscape_and_session_end(clip: Path, out: Path) -> None:
    print("[3] Hidden/no-inset landscape from first frame + SessionEnd exact prior screen", flush=True)
    before_jpg = http_jpg()
    before_rgb = decode_rgb(before_jpg)
    (out / "before.jpg").write_bytes(before_jpg)
    save_landscape(before_jpg, out / "before_raw.jpg", out / "before_landscape.jpg")
    base_stats = stats()

    body = open_greeting("tts", "sim-landscape-1")
    assert body["greet"]["kind"] == "tts" and body["greet"]["request_id"] == "sim-landscape-1"

    # Poll /greet/status until screen_listening and TCP :5088 connect probe works.
    def ready_to_stream() -> bool:
        s = greet_status()
        return s["state"] in ("opening", "playing") and s["screen_listening"] is True

    wait_until(ready_to_stream, timeout=10.0, interval=0.1, what="greet listening")
    assert tcp_can_connect(), "TCP 5088 connect probe failed while screen_listening"
    # Give rxLoop a moment to return to Listening after the probe's clean close.

    with StreamRunner(clip, duration=7.0, audio=False) as runner:
        wait_until(
            lambda: (st := stats())["stream"]["video_presented"] >= 12 and st["stream"]["active"],
            timeout=10.0, interval=0.2, what="video frames presented",
        )
        st_playing = wait_until(
            lambda: (s := greet_status())["state"] == "playing" and s,
            timeout=5.0, what="greet status playing",
        )
        assert st_playing["port"] == 5088 and st_playing["screen_listening"] is True
        assert st_playing["ui_mode"] == "hidden", st_playing

        # Capture well inside the first 4 seconds (before normal kAutoHideMs).
        jpg1 = http_jpg()
        assert_landscape_full_frame(jpg1, "greeting ~1.5s (before 4s auto-hide)")
        save_landscape(jpg1, out / "during_1_raw.jpg", out / "during_1_landscape.jpg")
        rgb1 = decode_rgb(jpg1)
        assert mean_diff(before_rgb, rgb1) > 40.0, mean_diff(before_rgb, rgb1)

        st1 = stats()
        assert st1["stream"]["width"] == 1280 and st1["stream"]["height"] == 720, st1["stream"]
        assert st1["stream"]["fps"] == 15, st1["stream"]
        assert st1["greet"]["state"] == "playing", st1["greet"]

        # Second POST with different request_id mid-play: 409 and stream not restarted.
        pts_before = st1["stream"]["last_video_pts_us"]
        presented_before = st1["stream"]["video_presented"]
        code, busy = http_json("/greet/play", {"kind": "expression", "request_id": "other"})
        assert code == 409 and busy["error"] == "greet_busy", (code, busy)
        time.sleep(0.6)
        st2 = stats()
        assert st2["stream"]["video_presented"] > presented_before, (
            presented_before, st2["stream"]["video_presented"],
        )
        assert st2["stream"]["last_video_pts_us"] > pts_before, "stream restarted (pts went backwards)"
        jpg2 = http_jpg()
        assert_landscape_full_frame(jpg2, "greeting still full-frame after 409")
        save_landscape(jpg2, out / "during_2_raw.jpg", out / "during_2_landscape.jpg")

    # StreamRunner exit joins serve_once (SessionEnd already sent at duration_s).
    t_end = time.monotonic()
    idle_after = wait_greet_idle(timeout=6.0)
    elapsed_to_idle = time.monotonic() - t_end
    assert idle_after["reason"] == "session_end", idle_after
    assert idle_after["screen_listening"] is False
    time.sleep(1.2)  # let prior screen paint after pop

    after_jpg = http_jpg()
    save_landscape(after_jpg, out / "after_end_raw.jpg", out / "after_end_landscape.jpg")
    after_rgb = decode_rgb(after_jpg)
    diff = mean_diff(before_rgb, after_rgb)
    close = close_fraction(before_rgb, after_rgb)
    end_stats = stats()
    print(f"  SessionEnd -> idle in {elapsed_to_idle:.2f}s; before/after mean_diff={diff:.3f}, "
          f"close_frac={close:.4f}; heap internal {base_stats['heap']['internal_free']}->"
          f"{end_stats['heap']['internal_free']}, psram {base_stats['heap']['psram_free']}->"
          f"{end_stats['heap']['psram_free']}", flush=True)
    assert diff < 2.5 and close > 0.97, (diff, close)
    assert end_stats["stream"]["active"] is False
    assert_port_closed_5088()
    assert abs(end_stats["heap"]["psram_free"] - base_stats["heap"]["psram_free"]) < 512 * 1024


def verify_non_shelf_prior_screen_and_stops(clip: Path, out: Path) -> None:
    print("[4] exact non-shelf prior screen, /greet/stop, touch interrupt, external top() pop", flush=True)
    # Open Settings (HomeScreen) above shelf, then Wi-Fi/Display page — stack depth >= 2,
    # visually distinct from shelf root. Use voicecmd planner for a clean pushed screen.
    harness_global.cmd("voicecmd planner")
    time.sleep(2.5)
    harness_global.settle(1500)
    prior_jpg = http_jpg()
    time.sleep(0.8)
    prior_later_jpg = http_jpg()
    self_diff = mean_diff(decode_rgb(prior_jpg), decode_rgb(prior_later_jpg))
    shelf_default_rgb = decode_rgb(
        (out / "before.jpg").read_bytes() if (out / "before.jpg").exists() else http_jpg()
    )
    prior_rgb = decode_rgb(prior_jpg)
    assert mean_diff(prior_rgb, shelf_default_rgb) > 5.0, "prior screen should differ from shelf home"

    # (a) /greet/stop mid-play with custom reason. Open FIRST, then connect stream
    # (same order as greet_play.py). Never trust stale live_stats counters — gate
    # on per-session greet state "playing" AND stream.active.
    def fresh_playing(min_frames: int) -> bool:
        s = greet_status()
        st = stats()["stream"]
        return s["state"] == "playing" and st["active"] and st["video_presented"] > min_frames

    with StreamRunner(clip, duration=30.0, audio=False) as runner:
        open_greeting("expression", "sim-non-shelf-stop")
        wait_until(lambda: fresh_playing(10), timeout=10.0,
                   what="fresh greeting frames before stop")
        runner.allow_disconnect = True
        code, body = http_json("/greet/stop", {"reason": "speech"})
        assert code == 200 and body["stopped"] is True, (code, body)
        idle = wait_greet_idle(timeout=5.0)
        assert idle["reason"] == "speech", idle
    time.sleep(1.2)
    after_stop_rgb = decode_rgb(http_jpg())
    d_stop = mean_diff(prior_rgb, after_stop_rgb)
    d_vs_shelf = mean_diff(after_stop_rgb, shelf_default_rgb)
    print(f"  after /greet/stop: diff(prior)={d_stop:.3f} (self_noise={self_diff:.3f}), "
          f"diff(default shelf)={d_vs_shelf:.2f}", flush=True)
    assert d_stop < max(2.5, self_diff * 5), (d_stop, self_diff)
    assert d_vs_shelf > 5.0, "did NOT return to the non-shelf prior screen"
    assert_port_closed_5088()

    # (b) Touch interrupt while Playing -> local exit, returns to exact prior screen.
    with StreamRunner(clip, duration=30.0, audio=False) as runner:
        open_greeting("manual", "sim-touch-play")
        wait_until(lambda: fresh_playing(12), timeout=10.0,
                   what="fresh greeting frames before touch")
        runner.allow_disconnect = True
        # Tap landscape centre -> raw (y, 1280-x) = (360, 640).
        harness_global.tap(360, 640)
        idle = wait_greet_idle(timeout=4.0)
        assert idle["reason"] == "touch", idle
    time.sleep(1.2)
    d_touch = mean_diff(prior_rgb, decode_rgb(http_jpg()))
    assert d_touch < max(2.5, self_diff * 5), (d_touch, self_diff)
    assert_port_closed_5088()
    print("  touch during Playing exits to exact prior screen OK", flush=True)

    # (c) Touch interrupt while still opening/Listening (loader on screen).
    open_greeting("expression", "sim-touch-loading")
    wait_until(lambda: greet_status()["screen_listening"] is True, timeout=5.0,
               what="listening before loader touch")
    time.sleep(0.6)  # loader visible, state still opening
    assert greet_status()["state"] == "opening", greet_status()
    harness_global.tap(200, 900)
    idle = wait_greet_idle(timeout=4.0)
    assert idle["reason"] == "touch", idle
    assert_port_closed_5088()
    print("  touch during loader/opening exits OK", flush=True)

    # (d) External voice top() navigation preempts greeting cleanly (no 409 afterwards).
    with StreamRunner(clip, duration=20.0, audio=False) as runner:
        open_greeting("tts", "sim-preempt-voice")
        wait_until(lambda: fresh_playing(8), timeout=10.0,
                   what="fresh greeting frames before voice preemption")
        runner.allow_disconnect = True
        harness_global.cmd("voicecmd music")
        time.sleep(2.5)
        idle = wait_greet_idle(timeout=5.0)
        assert idle["screen_listening"] is False
        assert_port_closed_5088()
        assert stats()["stream"]["active"] is False
    # Greeting can open again immediately after preemption (never stuck 409).
    open_greeting("manual", "sim-after-preempt")
    wait_until(lambda: greet_status()["screen_listening"] is True, timeout=5.0,
               what="reopen after preemption")
    http_json("/greet/stop", {})
    wait_greet_idle(timeout=5.0)
    # Return to shelf root cleanly for remaining checks.
    harness_global.cmd("voicecmd exit")
    time.sleep(1.5)
    harness_global.cmd("voicecmd exit")
    time.sleep(1.5)
    assert_port_closed_5088()

    # (e) Open -> immediate /greet/stop before any stream connects cancels cleanly
    # (never leaves a stranded greeting screen or a leaked listener on :5088).
    prior_now = decode_rgb(http_jpg())
    open_greeting("tts", "sim-immediate-cancel")
    code, body = http_json("/greet/stop", {"reason": "cancel_race"})
    assert code == 200 and body["stopped"] is True, (code, body)
    idle = wait_greet_idle(timeout=5.0)
    assert idle["screen_listening"] is False and idle["screen_present"] is False, idle
    time.sleep(0.6)
    assert_port_closed_5088()
    assert mean_diff(prior_now, decode_rgb(http_jpg())) < 4.0
    print("  immediate open->stop cancellation leaves no screen/listener OK", flush=True)


def verify_audio_pcm(clip: Path, out: Path) -> None:
    print("[5] AudioPcmS16le during greeting: audio_presented grows, drift bounded, clean exit", flush=True)
    before = stats()["heap"]
    prior_jpg = http_jpg()
    prior_rgb = decode_rgb(prior_jpg)
    open_greeting("tts", "sim-audio-pcm")
    pcm_rows: list[dict] = []
    with StreamRunner(clip, duration=9.0, audio=True, gain=0.12) as runner:
        wait_until(
            lambda: (st := stats())["stream"]["audio_presented"] > 40
            and st["stream"]["video_presented"] > 15 and st["stream"]["active"]
            and greet_status()["state"] == "playing",
            timeout=12.0, interval=0.2, what="audio + video presenting",
        )
        took_still = False
        while runner.thread is not None and runner.thread.is_alive():
            st = stats()["stream"]
            if st["audio_presented"] > 0 and st["video_presented"] > 0 and st["active"]:
                pcm_rows.append(st)
            if not took_still and len(pcm_rows) >= 5:
                jpg = http_jpg()
                assert_landscape_full_frame(jpg, "audio PCM greeting full-frame")
                save_landscape(jpg, out / "audio_during_raw.jpg", out / "audio_during_landscape.jpg")
                took_still = True
            time.sleep(0.4)
        last = stats()["stream"]
    assert len(pcm_rows) >= 4, f"too few active PCM samples collected: {len(pcm_rows)}"
    assert last["audio_presented"] > pcm_rows[-1]["audio_presented"] or pcm_rows[-1]["audio_presented"] >= 300
    assert last["audio_dropped"] < 50, ("audio_dropped", last["audio_dropped"])
    drifts = [r["av_drift_us"] for r in pcm_rows]
    abs_drifts = sorted(abs(d) for d in drifts)
    max_abs_drift = max(abs_drifts)
    mean_abs_drift = sum(abs_drifts) / len(abs_drifts)
    mean_drift = sum(drifts) / len(drifts)
    p95_idx = min(len(abs_drifts) - 1, max(0, round(0.95 * (len(abs_drifts) - 1))))
    p95_abs_drift = abs_drifts[p95_idx]
    print(f"  PCM stream: audio_presented={last['audio_presented']}, "
          f"video_presented={last['video_presented']}, audio_dropped={last['audio_dropped']}, "
          f"video_dropped={last['video_dropped']}, video_late={last['video_late']}, n_drift={len(drifts)}, "
          f"drift_us mean={mean_drift:.0f} mean_abs={mean_abs_drift:.0f} min={min(drifts)} max={max(drifts)} "
          f"p95_abs={p95_abs_drift} max_abs={max_abs_drift}", flush=True)
    assert mean_abs_drift <= 100_000, f"simulator mean |av_drift_us| too high: {mean_abs_drift}"
    assert last["video_dropped"] == 0 and last["audio_dropped"] == 0, (
        last["video_dropped"], last["audio_dropped"],
    )
    (out / "audio_sim_stats.json").write_text(
        json.dumps({"last": last, "active_samples": pcm_rows}, indent=2)
    )
    wait_greet_idle(timeout=6.0)
    time.sleep(1.2)
    after = stats()["heap"]
    print(f"  after audio: heap internal {before['internal_free']}->{after['internal_free']}, "
          f"psram {before['psram_free']}->{after['psram_free']}", flush=True)
    assert mean_diff(prior_rgb, decode_rgb(http_jpg())) < 3.0
    assert abs(after["psram_free"] - before["psram_free"]) < 512 * 1024
    assert_port_closed_5088()


def verify_timeouts_and_error_restore() -> None:
    print("[6] device open-timeout and stream-error auto-pop to exact prior screen", flush=True)
    prior_rgb = decode_rgb(http_jpg())

    # Open timeout: leave greeting Listening (loader showing, nobody connects).
    open_greeting("expression", "sim-open-timeout")
    wait_until(lambda: greet_status()["screen_listening"] is True, timeout=5.0,
               what="listening for timeout test")
    t_open = time.monotonic()
    # Stay on the loader past the normal 4 s kAutoHideMs window: must STILL be Hidden
    # (normal LiveStreamScreen or non-Playing Hidden would show 80 px Bars).
    time.sleep(max(0.0, 5.2 - (time.monotonic() - t_open)))
    mid = greet_status()
    assert mid["state"] == "opening" and mid["ui_mode"] == "hidden", mid
    # Device backstop timeout (15 s continuous non-playing) pops back by itself.
    idle = wait_greet_idle(timeout=13.0)
    elapsed_to_idle = time.monotonic() - t_open
    assert idle["reason"] == "open_timeout", idle
    assert idle["screen_present"] is False and idle["screen_listening"] is False, idle
    time.sleep(1.2)
    diff_timeout = mean_diff(prior_rgb, decode_rgb(http_jpg()))
    assert_port_closed_5088()
    assert diff_timeout < 3.0, diff_timeout
    print(f"  open timeout popped after ~{5.2 + elapsed_to_idle:.1f}s (reason=open_timeout), "
          f"ui_mode stayed hidden past 4s, diff(prior)={diff_timeout:.3f}", flush=True)

    # Stream error: connect to :5088 and send an invalid T5M1 header (bad magic).
    open_greeting("manual", "sim-error-pop")
    wait_until(lambda: greet_status()["screen_listening"] is True, timeout=5.0,
               what="listening for error test")
    with socket.create_connection(("127.0.0.1", 5088), timeout=2.0) as sock:
        sock.sendall(b"XXXX" + b"\x00" * 32)
        time.sleep(0.1)
    idle = wait_greet_idle(timeout=6.0)
    assert idle["reason"] == "stream_error", idle
    assert idle["screen_present"] is False and idle["screen_listening"] is False, idle
    time.sleep(1.2)
    diff_err = mean_diff(prior_rgb, decode_rgb(http_jpg()))
    assert_port_closed_5088()
    assert diff_err < 3.0, diff_err
    print(f"  bad-header stream error popped after ~1.5s (reason=stream_error), "
          f"diff(prior)={diff_err:.3f}", flush=True)


def verify_greet_play_cli(clip: Path) -> None:
    if not GREET_PLAY_PY.is_file():
        print(f"[6] SKIP greet_play.py CLI ({GREET_PLAY_PY} not present outside thinking tree)", flush=True)
        return
    print("[7] real greet_play.py CLI end-to-end against simulator", flush=True)
    prior_rgb = decode_rgb(http_jpg())
    proc = subprocess.Popen(
        [
            sys.executable, str(GREET_PLAY_PY),
            "--device", "127.0.0.1",
            "--file", str(clip),
            "--kind", "tts",
            "--duration", "5",
            "--fps", "15",
            "--width", "1280",
            "--height", "720",
            "--video-quality", "8",
        ],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
    )
    saw_playing = False
    deadline = time.monotonic() + 12.0
    while time.monotonic() < deadline and proc.poll() is None:
        s = greet_status()
        if s["state"] == "playing":
            saw_playing = True
            break
        time.sleep(0.15)
    assert saw_playing, f"greet_play.py never reached playing; proc.poll={proc.poll()}"
    out_text, _ = proc.communicate(timeout=30)
    print(out_text.strip(), flush=True)
    assert proc.returncode == 0, f"greet_play.py exited {proc.returncode}: {out_text}"
    wait_greet_idle(timeout=6.0)
    time.sleep(1.2)
    assert mean_diff(prior_rgb, decode_rgb(http_jpg())) < 3.0
    assert_port_closed_5088()
    print("  greet_play.py CLI PASS", flush=True)


harness_global: Harness


def verify(sim: Path, out: Path, show_log: bool) -> None:
    global harness_global
    station = MockStation()
    out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="tab5-greet-verify-") as temp:
        nvs = Path(temp) / "nvs.toml"
        nvs.write_text(
            "[tab5mediaplayer]\n"
            "shelfmember: u8 = 1\n"
            "shelfdark: u8 = 0\n"
            "wifi: u8 = 1\n"
            "\n"
            "[wifi]\n"
            'ssid = "TestNet"\n'
            'pass = ""\n',
            encoding="utf-8",
        )
        os.environ["TAB5_STATION_HOST"] = "127.0.0.1"
        os.environ["TAB5_STATION_PORT"] = str(station.port)
        os.environ["SIMULATOR_NVS_PATH"] = str(nvs)
        os.environ.setdefault("SIMULATOR_SDCARD_PATH", str(ROOT / "simulator" / "sdcard"))
        os.environ.setdefault("SIMULATOR_USBH_MSC_PATH", str(ROOT / "simulator" / "usb"))
        os.environ.setdefault("SIMULATOR_USBH_UVC_PATH", str(ROOT / "simulator" / "uvc"))

        clip = Path(temp) / "test-169.mp4"
        make_clip(clip, duration=60.0)

        link = SimLink(str(sim), headless=True, log=show_log)
        harness = Harness(link, sys.stderr if show_log else None)
        harness_global = harness
        try:
            harness.wait_ready()
            # NVS [wifi] ssid + [tab5mediaplayer] wifi: u8 = 1 make wifi::manager()
            # autoconnect TestNet via the fake backend (300 ms, Result::Ok).
            # No wifi-aps harness command needed (HARNESS_MAX_CMDS table is full).
            wait_until(lambda: tcp_port_open(5089), timeout=15.0, what=":5089 HTTP listener")
            wait_until(lambda: greet_status_or_none() is not None,
                       timeout=15.0, what="greet status route up")
            time.sleep(2.5)  # fake Wi-Fi autoconnect (300 ms) + shelf load
            harness.settle(3000)

            shelf_home_jpg = http_jpg()
            shelf_home_rgb = decode_rgb(shelf_home_jpg)
            (out / "shelf_home.jpg").write_bytes(shelf_home_jpg)

            def ensure_shelf_home() -> None:
                for _ in range(8):
                    if mean_diff(decode_rgb(http_jpg()), shelf_home_rgb) < 4.0:
                        return
                    harness.cmd("voicecmd exit")
                    time.sleep(1.2)
                raise AssertionError("could not return to shelf home via voicecmd exit")

            verify_routes_and_guards()
            verify_idempotent_open_and_request_id(clip, out)
            ensure_shelf_home()
            verify_landscape_and_session_end(clip, out)
            verify_non_shelf_prior_screen_and_stops(clip, out)
            ensure_shelf_home()
            verify_audio_pcm(clip, out)
            ensure_shelf_home()
            verify_timeouts_and_error_restore()
            ensure_shelf_home()
            verify_greet_play_cli(clip)
            assert_port_closed_5088()
            assert greet_status()["state"] == "idle"
            print("PASS: Tab5 /greet/play, /greet/stop, /greet/status, Hidden landscape first frame, "
                  "exact prior-screen restore, interrupts, allowlist and PCM audio", flush=True)
        finally:
            harness.quit()
            link.close()


def local_non_loopback_ip() -> str | None:
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        sock.connect(("192.0.2.1", 80))
        ip = sock.getsockname()[0]
        return None if ip.startswith("127.") else ip
    except OSError:
        return None
    finally:
        sock.close()


def tcp_port_open(port: int) -> bool:
    try:
        with socket.create_connection(("127.0.0.1", port), timeout=0.5):
            return True
    except OSError:
        return False


def greet_status_or_none():
    try:
        return greet_status()
    except (OSError, ValueError, AssertionError, HTTPError, URLError):
        return None


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sim", type=Path, help="existing simulator binary (skips build)")
    parser.add_argument("--out", type=Path, default=ROOT / "captures" / "greet-remote-open")
    parser.add_argument("--log", action="store_true", help="show simulator logs")
    args = parser.parse_args()
    sim = args.sim or build_simulator()
    try:
        verify(sim.resolve(), args.out.resolve(), args.log)
    except (AssertionError, HarnessError, OSError, ValueError, subprocess.SubprocessError) as error:
        print(f"FAIL: {error}", file=sys.stderr, flush=True)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
