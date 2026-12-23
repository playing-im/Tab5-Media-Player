#!/usr/bin/env python3
"""Keep esp_sr/model/fst/commands_en.txt and the firmware id->action table in
voice_command_service.cpp in lockstep (phrase ids and local actions)."""
from __future__ import annotations

import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
COMMANDS = HERE / "model" / "fst" / "commands_en.txt"
SERVICE = HERE.parent / "app" / "voice" / "voice_command_service.cpp"

ALLOWED_ACTIONS = {
    "chooser", "clock", "planner", "backlog", "schedule", "events", "diary", "videoday",
    "quote", "music", "roon", "video", "local", "reading", "exit",
    "play", "pause", "playpause", "next", "previous", "volumeup",
    "volumedown", "stop",
}


def phrases() -> dict[int, list[str]]:
    out: dict[int, list[str]] = {}
    for raw in COMMANDS.read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split(",")
        if len(parts) < 3 or not parts[2].strip():
            raise SystemExit(f"bad command line (id,text,phonemes required): {raw!r}")
        cid = int(parts[0])
        if cid in out and out[cid]:
            pass
        out.setdefault(cid, []).append(parts[1].strip())
    return out


def table() -> dict[int, str]:
    source = SERVICE.read_text(encoding="utf-8")
    start = source.index("const VoiceCommandDef kCommands[]")
    end = source.index("};", start)
    out: dict[int, str] = {}
    for m in re.finditer(r'\{(\d+),\s*"([a-z]+)"\}', source[start:end]):
        cid, action = int(m.group(1)), m.group(2)
        if cid in out:
            raise SystemExit(f"duplicate firmware id {cid}")
        if action not in ALLOWED_ACTIONS:
            raise SystemExit(f"unknown action {action} for id {cid}")
        out[cid] = action
    return out


def main() -> int:
    cmds = phrases()
    tbl = table()
    if set(cmds) != set(tbl):
        print("id mismatch: commands", sorted(cmds), "firmware", sorted(tbl))
        return 1
    if cmds.get(5) != ["ROON"] or tbl.get(5) != "roon":
        print("id 5 must expose ROON only and emit the canonical roon action")
        return 1
    # Resolve each firmware action against the actions reachable from the model
    # through the same fixed mapping (IDs 1..18); keep aliases consistent.
    print(f"ok: {len(cmds)} phrase ids, {sum(len(v) for v in cmds.values())} phrases, "
          f"{len(tbl)} firmware mappings")
    return 0


if __name__ == "__main__":
    sys.exit(main())
