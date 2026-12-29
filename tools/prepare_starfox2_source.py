#!/usr/bin/env python3
"""Supply UltraStarFox2's omitted audio files from the owner's retail ROM.

The layout contains offsets, sizes and Git blob IDs only. No audio is fetched
or generated. Validate the entire extraction before writing any file.
"""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import zlib


def prepare(rom_path: Path, source: Path, layout_path: Path, check_only: bool = False) -> int:
    layout = json.loads(layout_path.read_text(encoding="utf-8"))
    rom = rom_path.read_bytes()
    if len(rom) == 1048576 + 512:
        rom = rom[512:]
    if len(rom) != 1048576 or zlib.crc32(rom) != int(layout["retail_crc32"], 16):
        raise ValueError("Source preparation requires the unmodified retail Star Fox 2 USA/Europe ROM")
    if not (source / "SF2/BANK/INCBINS2.ASM").is_file():
        raise ValueError("UltraStarFox2 source directory was not found")
    records = []
    for entry in layout["files"]:
        name = entry["file"]
        if Path(name).name != name or not name.endswith(".BIN"):
            raise ValueError("Invalid source asset name in layout")
        data = rom[entry["offset"]:entry["offset"] + entry["size"]]
        blob = b"blob " + str(len(data)).encode("ascii") + b"\0" + data
        if len(data) != entry["size"] or hashlib.sha1(blob).hexdigest() != entry["git_blob"]:
            raise ValueError(f"Retail data does not match the source asset {name}")
        destination = source / "SF2/SOUND" / name
        if destination.exists() and destination.read_bytes() != data:
            raise ValueError(f"Refusing to replace a different local source asset {destination}")
        records.append((destination, data))
    if not check_only:
        for destination, data in records:
            if not destination.exists():
                destination.parent.mkdir(parents=True, exist_ok=True)
                destination.write_bytes(data)
    return len(records)


def main() -> int:
    root = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("rom", type=Path)
    parser.add_argument("--source", type=Path, default=root / "upstream-ultrastarfox2")
    parser.add_argument("--check-only", action="store_true")
    args = parser.parse_args()
    count = prepare(args.rom, args.source, root / "config/starfox2-sound-layout.json", args.check_only)
    print(f"Verified {count} source audio blocks" + ("" if args.check_only else " and supplied missing files locally"))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
