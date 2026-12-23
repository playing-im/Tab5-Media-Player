#!/usr/bin/env python3
"""Device memory-leak soak check for the Tab5 media-player.

Drives the real UI through the esp-devkit harness (`voicecmd`, touch
gestures) and samples the `mem` harness command (app/mem_harness.cpp) to
measure heap drift. Run it through the flake so pyserial is available:

    nix develop -c python3 tools/memleak_check.py \
        --port /dev/cu.usbmodem1301 --reset --scenario all

The check is intentionally coarse on purpose: a leak of a few hundred bytes
per screen switch is invisible in one cycle, so it warms caches first and
then fits a slope across repeated cycles. Thresholds tolerate allocator
fragmentation/noise; a genuine regression (like the old 140 B per /health
poll or 1.4 KB per Planner visit) fails by a wide margin.
"""

from __future__ import annotations

import argparse
import pathlib
import statistics
import sys
import time

ROOT = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "esp-devkit" / "tools" / "harness"))
from harness import Harness, SerialLink, SimLink  # noqa: E402


SCREENS = ["quote", "clock", "avatar", "music", "planner"]


def read_mem(harness: Harness) -> dict[str, int]:
    parts = harness.cmd("mem")
    values: dict[str, int] = {}
    for token in parts[1:]:
        key, _, value = token.partition("=")
        if value:
            values[key] = int(value)
    return values


def voice_action(harness: Harness, action: str) -> None:
    harness.cmd(f"voicecmd {action}")


def open_screen(harness: Harness, action: str, dwell: float = 2.0) -> None:
    voice_action(harness, action)
    time.sleep(dwell)


def close_screen(harness: Harness, after: float = 1.2) -> None:
    voice_action(harness, "exit")
    time.sleep(after)


def swipe(harness: Harness, x0: int, y0: int, x1: int, y1: int, steps: int = 3) -> None:
    harness.down(x0, y0)
    time.sleep(0.1)
    for i in range(1, steps + 1):
        harness.move(x0 + (x1 - x0) * i // steps, y0 + (y1 - y0) * i // steps)
        time.sleep(0.08)
    harness.up()
    time.sleep(0.3)


def slope(samples: list[int]) -> float:
    """Least-squares slope of samples against their index (bytes/cycle)."""
    if len(samples) < 2:
        return 0.0
    n = len(samples)
    x_mean = (n - 1) / 2.0
    y_mean = statistics.mean(samples)
    num = sum((i - x_mean) * (y - y_mean) for i, y in enumerate(samples))
    den = sum((i - x_mean) ** 2 for i in range(n))
    return num / den if den else 0.0



def sample_quiet(
    harness: Harness, count: int = 6, interval: float = 0.25
) -> dict[str, int]:
    """Best (freest) heap readings over a short window.

    The shelf polls /health in a short SPIRAM-stack task every 2 s; hitting
    one of its in-flight samples would look like a temporary 12 KB PSRAM and
    few-hundred-byte internal drop. Taking the maximum free value over a
    couple of seconds reports the settled state; a real leak lowers every
    sample in the window.
    """
    samples = []
    for index in range(count):
        samples.append(read_mem(harness))
        if index + 1 < count:
            time.sleep(interval)
    return {key: max(s[key] for s in samples) for key in samples[0]}


def wait_settled(
    harness: Harness,
    min_wait: float = 3.0,
    timeout: float = 30.0,
    interval: float = 1.0,
    int_tolerance: int = 256,
    psram_tolerance: int = 32768,
    stable_rounds: int = 3,
) -> dict[str, int]:
    """Wait until a screen has finished (re)loading its content.

    A member switch reloads the manifest and every poster; sampling in the
    middle of that reads a half-loaded shelf and looks like a leak. Keep
    sampling until several consecutive readings agree.
    """
    deadline = time.monotonic() + timeout
    started = time.monotonic()
    previous = sample_quiet(harness, count=2, interval=0.2)
    rounds = 1
    while time.monotonic() < deadline:
        time.sleep(interval)
        current = sample_quiet(harness, count=2, interval=0.2)
        if (
            abs(current["int_free"] - previous["int_free"]) <= int_tolerance
            and abs(current["psram_free"] - previous["psram_free"]) <= psram_tolerance
        ):
            rounds += 1
        else:
            rounds = 1
        previous = current
        if rounds >= stable_rounds and (time.monotonic() - started) >= min_wait:
            return current
    return previous


def wait_stable(
    harness: Harness,
    timeout: float = 20.0,
    interval: float = 1.0,
    int_tolerance: int = 256,
    psram_tolerance: int = 32768,
) -> dict[str, int]:
    """Wait until the boot/loading work has stopped moving the heaps."""
    deadline = time.monotonic() + timeout
    previous = sample_quiet(harness, count=3, interval=0.3)
    while time.monotonic() < deadline:
        time.sleep(interval)
        current = sample_quiet(harness, count=3, interval=0.3)
        if (
            abs(current["int_free"] - previous["int_free"]) <= int_tolerance
            and abs(current["psram_free"] - previous["psram_free"]) <= psram_tolerance
        ):
            return current
        previous = current
    return previous

def print_row(label: str, mem: dict[str, int]) -> None:
    print(
        f"{label:<14} int_free={mem['int_free']:>6} "
        f"int_largest={mem['int_largest']:>5} "
        f"psram_free={mem['psram_free']:>8} "
        f"psram_largest={mem['psram_largest']:>8}",
        flush=True,
    )


def check_series(
    name: str,
    rows: list[dict[str, int]],
    args: argparse.Namespace,
) -> list[str]:
    failures: list[str] = []
    if not rows:
        return [f"{name}: no samples"]
    # The first measured cycle can still take a one-time hit - a poster or a
    # quote landing in the cache after the warm-up. A leak shows in every
    # later cycle, so the slope and the drop are measured on the steady part
    # (everything after that first sample).
    steady = rows[1:] if len(rows) > 2 else rows
    if len(steady) < len(rows):
        print(
            f"  {name}: one-time step after warm-up: "
            f"int {rows[0]['int_free'] - rows[1]['int_free']:+d} B, "
            f"psram {rows[0]['psram_free'] - rows[1]['psram_free']:+d} B",
            flush=True,
        )
    int_free = [r["int_free"] for r in steady]
    psram_free = [r["psram_free"] for r in steady]
    largest = min(r["int_largest"] for r in steady)
    int_leak_slope = -slope(int_free)
    psram_leak_slope = -slope(psram_free)
    int_drop = int_free[0] - int_free[-1]
    print(
        f"  {name}: int leak slope {int_leak_slope:+.1f} B/cycle, "
        f"drop {int_drop:+d} B over {len(steady)} cycle(s); "
        f"psram leak slope {psram_leak_slope:+.1f} B/cycle; "
        f"min int_largest {largest}",
        flush=True,
    )
    if int_leak_slope > args.max_slope:
        failures.append(
            f"{name}: internal leak slope {int_leak_slope:.1f} B/cycle > {args.max_slope}"
        )
    if int_drop > args.max_drop:
        failures.append(f"{name}: internal free dropped {int_drop} B > {args.max_drop}")
    if psram_leak_slope > args.max_psram_slope:
        failures.append(
            f"{name}: PSRAM leak slope {psram_leak_slope:.1f} B/cycle > {args.max_psram_slope}"
        )
    if largest < args.min_largest:
        failures.append(f"{name}: internal largest block {largest} < {args.min_largest}")
    return failures


def scenario_idle(harness: Harness, args: argparse.Namespace) -> list[str]:
    print(f"\n== idle ({args.idle_seconds}s, no screen changes) ==", flush=True)
    harness.settle(5000)
    time.sleep(0.5)
    before = sample_quiet(harness)
    print_row("idle-before", before)
    time.sleep(args.idle_seconds)
    after = sample_quiet(harness)
    print_row("idle-after", after)
    drop = before["int_free"] - after["int_free"]
    psram_drop = before["psram_free"] - after["psram_free"]
    print(
        f"  idle: int_free change {-drop:+d} B, psram_free change {-psram_drop:+d} B",
        flush=True,
    )
    failures = []
    if drop > args.idle_max_drop:
        failures.append(f"idle: internal free dropped {drop} B > {args.idle_max_drop}")
    if psram_drop > args.idle_max_psram_drop:
        failures.append(
            f"idle: PSRAM free dropped {psram_drop} B > {args.idle_max_psram_drop}"
        )
    return failures


def run_screen_cycle(harness: Harness, name: str) -> None:
    open_screen(harness, name)
    close_screen(harness)


def scenario_screens(harness: Harness, args: argparse.Namespace) -> list[str]:
    print("\n== screen open/close cycles ==", flush=True)
    for _ in range(args.warmup):
        for name in SCREENS:
            run_screen_cycle(harness, name)
    time.sleep(1.0)
    print_row("baseline", sample_quiet(harness))
    rows: list[dict[str, int]] = []
    for cycle in range(args.cycles):
        for name in SCREENS:
            run_screen_cycle(harness, name)
        time.sleep(0.8)
        mem = sample_quiet(harness)
        rows.append(mem)
        print_row(f"cycle-{cycle + 1}", mem)
    return check_series("screens", rows, args)


def scenario_planner(harness: Harness, args: argparse.Namespace) -> list[str]:
    print("\n== planner interactions (week swipe + detail tap) ==", flush=True)
    info = harness.info()
    width, height = info["width"], info["height"]
    y = height // 2
    left, right = width // 4, (width * 3) // 4

    def planner_cycle() -> None:
        open_screen(harness, "planner")
        swipe(harness, right, y, left, y)  # next week
        time.sleep(1.4)
        swipe(harness, left, y, right, y)  # back to the original week
        time.sleep(1.4)
        harness.tap(width // 2, (height * 2) // 5)
        time.sleep(0.6)
        harness.tap(width // 2, (height * 2) // 5)
        time.sleep(0.4)
        close_screen(harness, after=1.5)

    for _ in range(args.warmup):
        planner_cycle()
    time.sleep(1.0)
    print_row("baseline", sample_quiet(harness))
    rows: list[dict[str, int]] = []
    for cycle in range(args.cycles):
        planner_cycle()
        time.sleep(0.8)
        mem = sample_quiet(harness)
        rows.append(mem)
        print_row(f"cycle-{cycle + 1}", mem)
    return check_series("planner", rows, args)


def scenario_tabs(harness: Harness, args: argparse.Namespace) -> list[str]:
    print("\n== shelf tab switches (list rebuild churn) ==", flush=True)

    def tab_cycle() -> None:
        for action in ("local", "reading", "video"):
            voice_action(harness, action)
            time.sleep(1.6)

    for _ in range(args.warmup):
        tab_cycle()
    time.sleep(1.0)
    print_row("baseline", sample_quiet(harness))
    rows: list[dict[str, int]] = []
    for cycle in range(args.cycles):
        tab_cycle()
        time.sleep(0.8)
        mem = sample_quiet(harness)
        rows.append(mem)
        print_row(f"cycle-{cycle + 1}", mem)
    return check_series("tabs", rows, args)


def switch_member(harness: Harness, member: str) -> None:
    # The avatar chooser shows Benben and Hygge as two cards; these are their
    # centres on the 720x1280 panel used by the device soak.
    cards = {"hygge": (380, 430), "benben": (380, 850)}
    voice_action(harness, "avatar")
    time.sleep(1.2)
    card = cards[member]
    harness.tap(card[0], card[1])
    # The manifest and every poster are reloaded; wait for that to settle
    # before anything is measured.
    wait_settled(harness)


def scenario_roon(harness: Harness, args: argparse.Namespace) -> list[str]:
    print("\n== Benben Roon open/close cycles ==", flush=True)
    switch_member(harness, "benben")
    for _ in range(args.warmup):
        run_screen_cycle(harness, "roon")
    time.sleep(1.0)
    print_row("baseline", sample_quiet(harness))
    rows: list[dict[str, int]] = []
    for cycle in range(args.cycles):
        run_screen_cycle(harness, "roon")
        time.sleep(0.8)
        mem = sample_quiet(harness)
        rows.append(mem)
        print_row(f"cycle-{cycle + 1}", mem)
    switch_member(harness, "hygge")
    return check_series("roon", rows, args)


def scenario_member(harness: Harness, args: argparse.Namespace) -> list[str]:
    print("\n== member switch (manifest + poster reload) ==", flush=True)

    def member_cycle() -> None:
        switch_member(harness, "hygge")
        switch_member(harness, "benben")

    for _ in range(args.warmup):
        member_cycle()
    switch_member(harness, "hygge")  # leave the device on Hygge
    print_row("baseline", sample_quiet(harness))
    rows: list[dict[str, int]] = []
    for cycle in range(args.cycles):
        member_cycle()
        switch_member(harness, "hygge")
        mem = sample_quiet(harness)
        rows.append(mem)
        print_row(f"cycle-{cycle + 1}", mem)
    return check_series("member", rows, args)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", help="serial port of the board (e.g. /dev/cu.usbmodem1301)")
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("--reset", action="store_true", help="reboot the board first")
    parser.add_argument(
        "--scenario",
        choices=["idle", "screens", "roon", "planner", "tabs", "member", "all"],
        default="all",
    )
    parser.add_argument("--cycles", type=int, default=4)
    parser.add_argument("--warmup", type=int, default=1)
    parser.add_argument("--idle-seconds", type=float, default=12.0)
    parser.add_argument("--max-slope", type=float, default=96.0,
                        help="max internal leak slope in bytes/cycle")
    parser.add_argument("--max-drop", type=int, default=512,
                        help="max internal free drop in bytes across a series")
    parser.add_argument("--max-psram-slope", type=float, default=4096.0,
                        help="max PSRAM leak slope in bytes/cycle")
    parser.add_argument("--min-largest", type=int, default=32768,
                        help="minimum acceptable internal largest free block")
    parser.add_argument("--idle-max-drop", type=int, default=512)
    parser.add_argument("--idle-max-psram-drop", type=int, default=4096)
    args = parser.parse_args()

    if not args.port:
        parser.error("--port is required (device soak test)")

    link = SerialLink(args.port, args.baud)
    harness = Harness(link)
    failures: list[str] = []
    try:
        harness.wait_ready(timeout=25.0)
        if args.reset:
            link.reset()
            harness.wait_ready(timeout=25.0)
            time.sleep(10.0)
        else:
            time.sleep(0.5)
        harness.settle(15000)
        wait_stable(harness)

        if args.scenario in ("idle", "all"):
            failures += scenario_idle(harness, args)
        if args.scenario in ("screens", "all"):
            failures += scenario_screens(harness, args)
        if args.scenario in ("roon", "all"):
            failures += scenario_roon(harness, args)
        if args.scenario in ("planner", "all"):
            failures += scenario_planner(harness, args)
        if args.scenario in ("tabs", "all"):
            failures += scenario_tabs(harness, args)
        if args.scenario in ("member", "all"):
            failures += scenario_member(harness, args)
    finally:
        harness.quit()
        link.close()

    if failures:
        print("\nFAIL", flush=True)
        for failure in failures:
            print(f"  - {failure}", flush=True)
        return 1
    print("\nPASS: no memory leak detected", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
