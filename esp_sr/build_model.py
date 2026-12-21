#!/usr/bin/env python3
"""Build the English ESP-SR MultiNet7 command model for Tab5.

Downloads the Espressif `mn7_en` model files at a pinned esp-sr commit,
replaces `multinet_model/fst/commands_en.txt` with the custom list in
`esp_sr/model/fst/commands_en.txt`, and packs a standalone `srmodels.bin`.
The normal IDF build already packs the same model via the esp-sr component
(sdkconfig pins CONFIG_SR_MN_EN_MULTINET7_QUANT + external path); this script
is for offline inspection/verification of the packed binary. The model lives
in flash; nothing is downloaded at runtime.

Usage:
  python3 build_model.py [--out srmodels.bin] [--cache-dir DIR]
"""
from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
import tempfile
import urllib.request
from pathlib import Path

ESP_SR_SHA = "3fb90c36cb4b6931b0059e4a9bee9a779ca468d2"
RAW_BASE = f"https://raw.githubusercontent.com/espressif/esp-sr/{ESP_SR_SHA}/model"
DOWNLOAD_FILES = (
    "movemodel.py",
    "pack_model.py",
    "multinet_model/mn7_en/_MODEL_INFO_",
    "multinet_model/mn7_en/mn7_data",
    "multinet_model/mn7_en/mn7_index",
    "multinet_model/mn7_en/vocab",
)

SDKCONFIG = """\
CONFIG_SR_MN_CN_NONE=y
CONFIG_SR_MN_EN_MULTINET7_QUANT=y
CONFIG_ESP_SR_EXTERNAL_MODEL_PATH=""
"""

MODEL_PARTITION_BYTES = 0x300000  # 3 MB model partition in partitions.csv


def _download(url: str, target: Path, retries: int = 3) -> None:
    target.parent.mkdir(parents=True, exist_ok=True)
    last_exc: Exception | None = None
    for _ in range(retries):
        try:
            with urllib.request.urlopen(url, timeout=60) as response:
                data = response.read()
            target.write_bytes(data)
            return
        except Exception as exc:  # noqa: BLE001 — retry transient network errors
            last_exc = exc
    raise SystemExit(f"download failed: {url}: {last_exc}")


def _copy_or_download(url: str, target: Path, cache_dir: Path | None) -> None:
    if cache_dir is not None:
        rel = url.removeprefix(RAW_BASE + "/")
        cached = cache_dir / rel
        if cached.is_file():
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(cached, target)
            return
    _download(url, target)
    if cache_dir is not None:
        rel = url.removeprefix(RAW_BASE + "/")
        cached = cache_dir / rel
        cached.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(target, cached)


def build(here: Path, out: Path, cache_dir: Path | None) -> Path:
    commands = here / "model" / "fst" / "commands_en.txt"
    if not commands.is_file():
        raise SystemExit(f"missing commands file: {commands}")

    with tempfile.TemporaryDirectory(prefix="esp-sr-model-") as tmp:
        root = Path(tmp)
        model_root = root / "model"
        for rel in DOWNLOAD_FILES:
            url = f"{RAW_BASE}/{rel}"
            _copy_or_download(url, model_root / rel, cache_dir)

        # Only our custom English command list goes into the packed `fst`
        # model directory; movemodel.py copies the whole directory.
        fst_dir = model_root / "multinet_model" / "fst"
        fst_dir.mkdir(parents=True, exist_ok=True)
        shutil.copy2(commands, fst_dir / "commands_en.txt")

        sdkconfig = root / "sdkconfig"
        sdkconfig.write_text(SDKCONFIG, encoding="utf-8")
        build_dir = root / "build"
        build_dir.mkdir()

        subprocess.run(
            [
                sys.executable,
                str(model_root / "movemodel.py"),
                "-d1",
                str(sdkconfig),
                "-d2",
                str(root),
                "-d3",
                str(build_dir),
            ],
            check=True,
        )
        artifact = build_dir / "srmodels" / "srmodels.bin"
        if not artifact.is_file():
            raise SystemExit("movemodel.py did not produce srmodels.bin")
        out.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(artifact, out)
        size = out.stat().st_size
        if size > MODEL_PARTITION_BYTES:
            raise SystemExit(
                f"srmodels.bin is {size} bytes; it must fit the 3 MB model partition"
            )
        print(f"wrote {out} ({size} bytes, {size / 1024:.1f} KiB)")
        return out


def main() -> None:
    here = Path(__file__).resolve().parent
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", default="/tmp/tab5-srmodels.bin")
    parser.add_argument(
        "--cache-dir",
        default=os.environ.get("ESP_SR_MODEL_CACHE") or "",
        help="optional directory to cache downloaded esp-sr model files",
    )
    args = parser.parse_args()
    cache = Path(args.cache_dir).expanduser() if args.cache_dir else None
    build(here, Path(args.out).expanduser(), cache)


if __name__ == "__main__":
    main()
