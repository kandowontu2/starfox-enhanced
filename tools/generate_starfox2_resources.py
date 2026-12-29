#!/usr/bin/env python3
"""Generate SF2 BPS deltas/symbols from the owner's local ROM and source build."""
from __future__ import annotations

import argparse
from collections import defaultdict
import hashlib
import json
from pathlib import Path
import struct
import zlib


def number(value: int) -> bytes:
    result = bytearray()
    while True:
        digit = value & 127
        value >>= 7
        if value == 0:
            result.append(digit | 128)
            return bytes(result)
        result.append(digit)
        value -= 1


def signed(value: int) -> bytes:
    return number((abs(value) << 1) | (value < 0))


def delta(source: bytes, target: bytes) -> bytes:
    # A bounded candidate index avoids storing every occurrence of padding.
    anchors: dict[bytes, list[int]] = defaultdict(list)
    for offset in range(len(source) - 3):
        entries = anchors[source[offset:offset+4]]
        if len(entries) < 16:
            entries.append(offset)
    output = bytearray(b"BPS1" + number(len(source)) + number(len(target)) + number(0))
    position = source_relative = target_relative = 0
    literal = bytearray()

    def flush() -> None:
        if literal:
            output.extend(number(((len(literal)-1) << 2) | 1))
            output.extend(literal)
            literal.clear()

    while position < len(target):
        length = 0
        if position < len(source) and source[position] == target[position]:
            limit = min(len(source), len(target))
            while position + length < limit and source[position+length] == target[position+length]:
                length += 1
        action, offset, best = 0, position, length
        if length < 16 and position + 4 <= len(target):
            for candidate in anchors.get(target[position:position+4], ()):
                count = 4
                limit = min(len(source)-candidate, len(target)-position)
                while count < limit and source[candidate+count] == target[position+count]:
                    count += 1
                if count > best:
                    action, offset, best = 2, candidate, count
            if position and target[position] == target[position-1]:
                count = 1
                while position+count < len(target) and target[position+count] == target[position]:
                    count += 1
                if count > best:
                    action, offset, best = 3, position-1, count
        if best < 4:
            literal.append(target[position])
            position += 1
            continue
        flush()
        output.extend(number(((best-1) << 2) | action))
        if action == 2:
            output.extend(signed(offset-source_relative))
            source_relative = offset+best
        elif action == 3:
            output.extend(signed(offset-target_relative))
            target_relative = offset+best
        position += best
    flush()
    output.extend(struct.pack("<II", zlib.crc32(source), zlib.crc32(target)))
    output.extend(struct.pack("<I", zlib.crc32(output)))
    return bytes(output)


def retail(path: Path, checksum: int) -> bytes:
    data = path.read_bytes()
    if len(data) == 1049088:
        data = data[512:]
    if len(data) != 1048576 or zlib.crc32(data) != checksum:
        raise ValueError(f"Not the required unmodified retail SF2 cartridge: {path.name}")
    return data


def literal_spans(patch: bytes) -> list[tuple[int, int]]:
    """Return TargetRead ranges so unchanged cartridge audio stays referenced."""
    cursor = 4

    def read_number() -> int:
        nonlocal cursor
        value, shift = 0, 1
        while True:
            digit = patch[cursor]
            cursor += 1
            value += (digit & 127) * shift
            if digit & 128:
                return value
            shift <<= 7
            value += shift

    read_number()
    target_size = read_number()
    metadata_size = read_number()
    cursor += metadata_size
    position, spans = 0, []
    while position < target_size:
        instruction = read_number()
        action, length = instruction & 3, (instruction >> 2) + 1
        if action == 1:
            spans.append((position, position+length))
            cursor += length
        elif action in (2, 3):
            read_number()
        position += length
    return spans


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--retail", type=Path, required=True)
    parser.add_argument("--japan", type=Path, required=True)
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--symbols", type=Path, required=True)
    parser.add_argument("--output-root", type=Path, required=True)
    args = parser.parse_args()
    usa = retail(args.retail, 0x87653732)
    japan = retail(args.japan, 0x3753682f)
    built = args.source.read_bytes()
    symbols = args.symbols.read_bytes().replace(b"\r\n", b"\n").replace(b"\r", b"\n")
    if len(built) != 2097152 or not all(name in symbols for name in (b"INTRO_L", b"TRANSFER_L", b"MSETUPSCREEN")):
        raise ValueError("Expected the complete source-built SF2 cartridge and matching symbols")
    resources = {
        "assets/patches/starfox2-retail-to-source.bps": delta(usa, built),
        "assets/patches/starfox2-japan-to-usa.bps": delta(japan, usa),
        "assets/symbols/starfox2.txt": symbols,
    }
    layout = json.loads((Path(__file__).resolve().parent.parent / "config/starfox2-sound-layout.json").read_text())
    literals = literal_spans(resources["assets/patches/starfox2-retail-to-source.bps"])
    for entry in layout["files"]:
        start, end = entry["offset"], entry["offset"]+entry["size"]
        if built[start:end] != usa[start:end] or any(a < end and start < b for a,b in literals):
            raise ValueError(f"Patch would duplicate instead of referencing cartridge sound: {entry['file']}")
    for relative, content in resources.items():
        path = args.output_root / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(content)
        print(f"{relative}: {len(content)} bytes")
    receipt = {
        "source_repository": "https://github.com/Sunlitspace542/ultrastarfox2",
        "source_commit": "02499a4710ce009f27b180dc7da52c2e09556196",
        "source_size": len(built),
        "source_crc32": f"{zlib.crc32(built):08x}",
        "source_sha256": hashlib.sha256(built).hexdigest(),
        "resources": {name: {"size": len(data), "sha256": hashlib.sha256(data).hexdigest()}
                      for name, data in resources.items()},
    }
    (args.output_root / "config/starfox2-resources.json").write_text(json.dumps(receipt, indent=2)+"\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
