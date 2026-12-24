#!/usr/bin/env python3
"""Exercise Tab5 /display/status + /display/eco against the real simulator.

Run through the flake:

    nix develop -c python3 simulator/verify_display_eco.py

No production station or physical device is contacted. The checks cover the
bounded POST reader, NVS-backed settings, force/wake actions and the original
/screen/info route on the same listener.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import socket
import sys
import tempfile
import time
from urllib.error import HTTPError
from urllib.request import Request, urlopen

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "esp-devkit" / "tools" / "harness"))
from harness import Harness, HarnessError, SimLink  # noqa: E402
from verify_roon import build_simulator  # noqa: E402

BASE = "http://127.0.0.1:5089"


def call(path: str, payload: dict | None = None, method: str | None = None) -> tuple[int, dict]:
    data = None if payload is None else json.dumps(payload).encode("utf-8")
    request = Request(
        BASE + path,
        data=data,
        method=method or ("POST" if payload is not None else "GET"),
        headers={"Content-Type": "application/json"},
    )
    try:
        with urlopen(request, timeout=3) as response:
            return response.status, json.loads(response.read())
    except HTTPError as error:
        return error.code, json.loads(error.read())


def call_raw(path: str, raw: bytes) -> tuple[int, dict]:
    request = Request(
        BASE + path,
        data=raw,
        method="POST",
        headers={"Content-Type": "application/json"},
    )
    try:
        with urlopen(request, timeout=3) as response:
            return response.status, json.loads(response.read())
    except HTTPError as error:
        return error.code, json.loads(error.read())


def call_raw_segments(chunks: list[bytes]) -> tuple[int, dict]:
    with socket.create_connection(("127.0.0.1", 5089), timeout=3) as client:
        client.settimeout(3)
        for chunk in chunks:
            client.sendall(chunk)
            time.sleep(0.03)
        client.shutdown(socket.SHUT_WR)
        response = bytearray()
        while True:
            part = client.recv(4096)
            if not part:
                break
            response.extend(part)
    head, body = bytes(response).split(b"\r\n\r\n", 1)
    return int(head.split(b" ", 2)[1]), json.loads(body)


def verify(sim: Path, show_log: bool) -> None:
    with tempfile.TemporaryDirectory(prefix="tab5-display-eco-nvs-") as temp:
        nvs = Path(temp) / "nvs.toml"
        nvs.write_text("[tab5mediaplayer]\n", encoding="utf-8")
        fail_commit = Path(temp) / "fail-nvs-commit"
        os.environ["SIMULATOR_NVS_FAIL_COMMIT_PATH"] = str(fail_commit)
        os.environ["TAB5_STATION_HOST"] = "127.0.0.1"
        os.environ["TAB5_STATION_PORT"] = "59999"
        os.environ["SIMULATOR_NVS_PATH"] = str(nvs)
        os.environ.setdefault("SIMULATOR_SDCARD_PATH", str(ROOT / "simulator" / "sdcard"))
        os.environ.setdefault("SIMULATOR_USBH_MSC_PATH", str(ROOT / "simulator" / "usb"))
        os.environ.setdefault("SIMULATOR_USBH_UVC_PATH", str(ROOT / "simulator" / "uvc"))
        link = SimLink(str(sim), headless=True, log=show_log)
        harness = Harness(link, sys.stderr if show_log else None)
        try:
            harness.wait_ready()
            time.sleep(3.0)

            code, status = call("/display/status")
            assert code == 200 and status["ready"] is True, status
            assert status["enabled"] is True and status["timeout_ms"] == 1_800_000, status
            assert status["night_only"] is True and status["no_clock_allow_off"] is True, status
            assert status["screen_off"] is False and status["brightness"] == 80, status

            code, changed = call(
                "/display/eco",
                {
                    "on": False,
                    "timeout_ms": 600_000,
                    "night_only": False,
                    "no_clock_allow_off": False,
                },
            )
            assert code == 200 and changed["success"] is True, changed
            assert changed["enabled"] is False and changed["timeout_ms"] == 600_000, changed
            assert changed["night_only"] is False and changed["no_clock_allow_off"] is False, changed

            code, reread = call("/display/status")
            assert code == 200 and reread["enabled"] is False, reread
            assert reread["timeout_ms"] == 600_000 and reread["night_only"] is False, reread

            code, invalid = call("/display/eco", {"timeout_ms": 1})
            assert code == 400 and invalid["success"] is False, invalid
            code, invalid = call("/display/eco", {"on": "true"})
            assert code == 400 and "boolean" in invalid["error"], invalid
            code, invalid = call("/display/eco", {"on": False, "force": True})
            assert code == 400, invalid
            for malformed in (
                b'{"nested":{"force":true}}',
                b'{"force":true',
                b'{"force":true} trailing',
                b'["force"]',
                b'{"force":true,}',
                b'{"force":true}\x0b',
                b'{"force":true}\x0c',
            ):
                code, invalid = call_raw("/display/eco", malformed)
                assert code == 400 and invalid["error"] == "json parse error", (
                    malformed,
                    invalid,
                )
            code, invalid = call("/display/eco", {"future_setting": True})
            assert code == 400 and "required" in invalid["error"], invalid
            code, invalid = call("/display/eco", method="GET")
            assert code == 405, invalid
            code, still_disabled = call("/display/status")
            assert still_disabled["enabled"] is False and still_disabled["screen_off"] is False, still_disabled

            # Valid JSON may contain whitespace and unknown scalar fields.
            code, valid = call_raw(
                "/display/eco",
                b'{\n "on": true, "timeout_ms": 1200000, "future_scalar": "ok"\n}',
            )
            assert code == 200 and valid["enabled"] is True, valid
            assert valid["timeout_ms"] == 1_200_000, valid
            # Duplicate keys use the final value, like the Duo's JSON parser.
            code, duplicate = call_raw("/display/eco", b'{"on":false,"on":true}')
            assert code == 200 and duplicate["enabled"] is True, duplicate

            # The request-line/header/body split that used to lose POST data
            # must work just like a coalesced write.
            body = b'{"timeout_ms":1200000}'
            headers = (
                "POST /display/eco HTTP/1.1\r\n"
                "Host: 127.0.0.1\r\n"
                "Content-Type: application/json\r\n"
                f"Content-Length: {len(body)}\r\n"
                "Connection: close\r\n\r\n"
            ).encode("ascii")
            code, segmented = call_raw_segments(
                [headers[:37], headers[37:] + body[:4], body[4:]]
            )
            assert code == 200 and segmented["timeout_ms"] == 1_200_000, segmented

            # A failed final nvs_commit is reported and leaves the setting
            # dirty, so the exact same request succeeds after the fault clears.
            fail_commit.touch()
            code, commit_failed = call("/display/eco", {"timeout_ms": 1_800_000})
            assert code == 500 and "settings commit failed" in commit_failed["error"], commit_failed
            fail_commit.unlink()
            code, retried = call("/display/eco", {"timeout_ms": 1_800_000})
            assert code == 200 and retried["timeout_ms"] == 1_800_000, retried

            code, restored = call("/display/eco", {"restore_defaults": True})
            assert code == 200 and restored["enabled"] is True, restored
            assert restored["timeout_ms"] == 1_800_000, restored
            assert restored["night_only"] is True and restored["no_clock_allow_off"] is False, restored
            assert restored["screen_off"] is False, restored

            code, disabled = call("/display/eco", {"on": False})
            assert code == 200 and disabled["enabled"] is False, disabled
            # Restore is allowed to re-enable Eco before an atomic force; the
            # old enabled=false admission check must not reject this command.
            code, forced = call(
                "/display/eco", {"restore_defaults": True, "force": True}
            )
            assert code == 200 and forced["screen_off"] is True, forced
            assert forced["enabled"] is True and forced["timeout_ms"] == 1_800_000, forced
            assert forced["night_only"] is True and forced["no_clock_allow_off"] is False, forced
            assert forced["eco"] is True and forced["brightness"] == 0, forced
            # The Portal's backward-compatible Wake button sends on:true. It
            # must wake even though enabled was already true before force-off.
            code, woken = call("/display/eco", {"on": True})
            assert code == 200 and woken["screen_off"] is False, woken
            assert woken["enabled"] is True and woken["restore_brightness"] == 80, woken
            # The explicit new wake field has the same effect.
            code, forced = call("/display/eco", {"force": True})
            assert code == 200 and forced["screen_off"] is True, forced
            code, woken = call("/display/eco", {"wake": True})
            assert code == 200 and woken["screen_off"] is False, woken

            code, screen = call("/screen/info")
            assert code == 200 and screen["width"] == 720 and screen["height"] == 1280, screen

            persisted = nvs.read_text(encoding="utf-8")
            for key in ("screentimeout", "ecoenabled", "econight", "econoclock"):
                assert key in persisted, (key, persisted)
            print("PASS: Tab5 display status, Eco/Timeout, segmented/strict POST, force/wake, defaults and NVS", flush=True)
        finally:
            harness.quit()
            link.close()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sim", type=Path, help="existing simulator binary (skips build)")
    parser.add_argument("--log", action="store_true", help="show simulator logs")
    args = parser.parse_args()
    sim = args.sim or build_simulator()
    try:
        verify(sim.resolve(), args.log)
    except (AssertionError, HarnessError) as error:
        print(f"FAIL: {error}", file=sys.stderr, flush=True)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
