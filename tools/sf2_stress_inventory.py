#!/usr/bin/env python3
"""Source-derived SF2 stress-test inventory; no ROM, build, or scratch required.

    python tools/sf2_stress_inventory.py --summary
    python tools/sf2_stress_inventory.py > inventory.json
    python tools/sf2_stress_inventory.py --observed observed.json --summary
    python tools/sf2_stress_inventory.py --self-test --summary

The default inputs are the supplied upstream-ultrastarfox2/SF2 tree and
assets/symbols/starfox2.txt. Observations have this small schema:
{"map_ids": ["stg1map"], "enemy_ids": ["e_checker_planet"]}.
IDs are case-insensitive source labels. Enemy/path IDs also accept their
PATH_* symbol ID or P* entry address as integers, or 0x-prefixed strings.

This is a conservative static inventory, not an assembler or execution proof.
Linked map roots are required; unlinked BAT/test maps remain visible but are
not required. START_PATH entries are behavior IDs, including scenery, helpers,
weapons and bosses: they are not all hostile enemies. The required behavior
set is the transitive reference closure from linked maps, intersected with
compiled symbols. Only literal IFEQ/IFNE map guards are evaluated, so that closure is
an upper bound, including mutually exclusive difficulty/encounter variants.
All compiled path definitions are separately listed to expose coverage beyond
that closure. A dynamic result proves only the identifiers it actually logs.
The JSON stores identifiers, addresses, counts and source locations, never
source text, cartridge bytes or sound data. Output is stdout only.
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

IDENTIFIER = re.compile(r"\b[A-Za-z_][A-Za-z_0-9]*\b")
SYMBOL = re.compile(r"^([^\s]+)\s+\$([0-9a-f]+)\s*$", re.I)
START_PATH = re.compile(r"^\s*start_path\s+([\w]+)\b", re.I)
LINK = re.compile(r"^\s*(\w+)\s+(incmap|incmmap|incbmap)\s+(\w+)\b", re.I)


def source_lines(path: Path):
    # Legacy source is not consistently UTF-8; identifiers are ASCII.
    for number, raw in enumerate(path.read_text(encoding="latin1").splitlines(), 1):
        code = raw.split(";", 1)[0].rstrip().rstrip("\x1a")
        if code.strip():
            yield number, code


def enabled_lines(lines):
    """Discard literal false blocks while retaining both sides of unknown guards."""
    stack = []
    for number, code in lines:
        parts = code.strip().lower().split()
        op = parts[0]
        if op in ("ifeq", "ifne", "ifge", "ifgt", "ifle", "iflt", "ifd", "ifnd", "ifc", "ifnc"):
            condition = None
            if op in ("ifeq", "ifne") and len(parts) == 2 and parts[1].isdigit():
                condition = (int(parts[1]) == 0) == (op == "ifeq")
            stack.append(condition)
        elif op == "else" and stack:
            if stack[-1] is not None:
                stack[-1] = not stack[-1]
        elif op == "endc" and stack:
            stack.pop()
        elif False not in stack:
            yield number, code


def read_symbols(path: Path):
    result: dict[str, set[int]] = {}
    for line in path.read_text(encoding="latin1").splitlines():
        match = SYMBOL.fullmatch(line)
        if match:
            result.setdefault(match[1].lower(), set()).add(int(match[2], 16))
    if not result:
        raise ValueError(f"No symbols found in {path}")
    return result


def unique(symbols, name):
    values = symbols.get(name.lower(), set())
    return next(iter(values)) if len(values) == 1 else None


def inventory(source: Path, symbol_file: Path):
    symbols = read_symbols(symbol_file)
    map_dir = source / "MAPS"
    if not (map_dir / "MAPLIST.ASM").is_file() or not (source / "PATH").is_dir():
        raise ValueError(f"Expected SF2 MAPS/MAPLIST.ASM and PATH in {source}")
    relative = lambda path: path.relative_to(source).as_posix()
    links = {}
    for number, code in source_lines(map_dir / "MAPLIST.ASM"):
        match = LINK.fullmatch(code)
        if match:
            label, macro, name = (value.lower() for value in match.groups())
            folder = {"incmap": "", "incmmap": "MIS", "incbmap": "BAT"}[macro]
            links[(folder.lower(), name)] = (label, number)

    paths = {}
    path_code = []
    duplicate_definitions = []
    for file in sorted((source / "PATH").glob("*.ASM")):
        current = None
        for number, code in source_lines(file):
            match = START_PATH.match(code)
            if match:
                current = match[1].lower()
                if current in paths:
                    duplicate_definitions.append({"id": current, "source": relative(file), "line": number})
                else:
                    address = unique(symbols, "p" + current)
                    path_id = unique(symbols, "path_" + current)
                    paths[current] = {"id": current, "address": address, "path_id": path_id,
                        "compiled": address is not None and path_id is not None,
                        "source": relative(file), "line": number, "references": [], "depends_on": []}
            elif current:
                path_code.append((current, code))
    if not paths:
        raise ValueError("No START_PATH behavior definitions found")
    names = set(paths)

    def referenced(code):
        # P_ operators commonly reference entry labels p<name> or path_<name>.
        found = set()
        for token in IDENTIFIER.findall(code.lower()):
            for candidate in (token, token[1:] if token.startswith("p") else "",
                              token[5:] if token.startswith("path_") else ""):
                if candidate in names:
                    found.add(candidate)
        return found

    dependencies = {name: set() for name in paths}
    for current, code in path_code:
        dependencies[current].update(referenced(code) - {current})
    for name in paths:
        paths[name]["depends_on"] = sorted(dependencies[name])

    maps = []
    for file in sorted(map_dir.rglob("*.ASM")):
        if file.name.upper() == "MAPLIST.ASM":
            continue
        folder = file.parent.relative_to(map_dir).as_posix().lower()
        link = links.get(("" if folder == "." else folder, file.stem.lower()))
        label = link[0] if link else file.stem.lower() + "map"
        lines = list(enabled_lines(source_lines(file)))
        active = bool(lines) and link is not None and unique(symbols, label) is not None
        record = {"id": label if link else "unlinked:" + relative(file).lower(),
            "label": label, "address": unique(symbols, label), "source": relative(file),
            "active": active, "kind": "battle" if folder == "bat" else
                "demo" if file.stem.lower().startswith("demo") else
                "training" if file.stem.lower().startswith("tra") else "map",
            "enemy_ids": [], "spawn_count": 0, "sections": [], "difficulty_branches": []}
        enemies = set()
        for number, code in lines:
            stripped = code.strip()
            if code[0].isalpha() and re.fullmatch(r"\w+", stripped) and unique(symbols, stripped) is not None:
                record["sections"].append({"id": stripped.lower(),
                    "address": unique(symbols, stripped), "line": number})
            tokens = stripped.split(None, 1)
            macro = tokens[0].lower()
            if macro == "mapgotoiflevel" and len(tokens) == 2:
                args = [part.strip().lower() for part in tokens[1].split(",")]
                if len(args) == 2:
                    record["difficulty_branches"].append({"level": args[0], "target": args[1], "line": number})
            found = referenced(code)
            if found:
                record["spawn_count"] += 1
            for name in sorted(found):
                enemies.add(name)
                paths[name]["references"].append({"map_id": record["id"],
                    "source": relative(file), "line": number, "macro": macro})
        record["enemy_ids"] = sorted(enemies)
        maps.append(record)

    required_maps = sorted(record["id"] for record in maps if record["active"])
    pending = {name for record in maps if record["active"] for name in record["enemy_ids"]}
    closure = set()
    while pending:
        name = pending.pop()
        if name not in closure:
            closure.add(name)
            pending.update(dependencies[name] - closure)
    required_enemies = sorted(name for name in closure if paths[name]["compiled"])
    for name, record in paths.items():
        record["required"] = name in required_enemies
    return {"schema_version": 1, "scope": "conservative source references; not execution proof",
        "maps": maps, "enemies": [paths[name] for name in sorted(paths)],
        "required": {"map_ids": required_maps, "enemy_ids": required_enemies},
        "diagnostics": {"duplicate_path_definitions": duplicate_definitions,
            "uncompiled_referenced_paths": sorted(name for name in closure if not paths[name]["compiled"])},
        "summary": {"maps": len(maps), "linked_maps": len(required_maps),
            "unlinked_battle_maps": sum(record["kind"] == "battle" and not record["active"] for record in maps),
            "path_definitions": len(paths), "compiled_paths": sum(record["compiled"] for record in paths.values()),
            "required_paths": len(required_enemies)}}


def compare(data, observed):
    result = {}
    for category, records in (("map_ids", data["maps"]), ("enemy_ids", data["enemies"])):
        aliases = {}
        for record in records:
            if category == "map_ids" and not record.get("active", True):
                continue
            aliases.setdefault(record["id"], set()).add(record["id"])
            for key in (("address",) if category == "map_ids" else ("address", "path_id")):
                if record.get(key) is not None:
                    aliases.setdefault(record[key], set()).add(record["id"])
        values = observed.get(category, [])
        if not isinstance(values, list):
            raise ValueError(f"Observed {category} must be a JSON array")
        # Raw dispatch addresses also contain ordinary commands inside paths.
        # Only exact, unique entry points earn coverage.
        field, trace = (("address", "map_commands") if category == "map_ids"
                        else ("path_id", "path_commands"))
        commands = observed.get(trace, [])
        if not isinstance(commands, list) or any(type(pc) is not int or pc < 0 for pc in commands):
            raise ValueError(f"Invalid {trace}")
        fetched = set(commands)
        values = values + sorted({r[field] for r in records if r.get(field) in fetched and r.get("active", True)})
        seen, unknown, ambiguous = set(), [], []
        for value in values:
            key = value.lower() if isinstance(value, str) else value
            if isinstance(key, str) and key.startswith("0x"):
                key = int(key, 16)
            if not isinstance(key, (int, str)) or isinstance(key, bool):
                raise ValueError(f"Invalid observed {category} identifier: {value!r}")
            matches = aliases.get(key, set())
            if len(matches) == 1:
                seen.update(matches)
            elif matches:
                ambiguous.append(value)
            else:
                unknown.append(value)
        missing = sorted(set(data["required"][category]) - seen)
        result[category] = {"required": len(data["required"][category]), "observed": len(seen.intersection(data["required"][category])), "seen": sorted(seen),
            "missing": missing, "unknown": unknown, "ambiguous": ambiguous}
    result["complete"] = all(not group["missing"] and not group["unknown"] and not group["ambiguous"]
        for group in (result["map_ids"], result["enemy_ids"]))
    return result


def self_test():
    assert list(enabled_lines(enumerate(["IFEQ 1", "IFEQ 0", "skip", "ENDC", "else", "keep", "endc"]))) == [(5, "keep")]
    assert SYMBOL.fullmatch("PATH_FOO\t$00000042").groups() == ("PATH_FOO", "00000042")
    assert START_PATH.match("\tSTART_PATH e_foo").group(1) == "e_foo"
    assert LINK.fullmatch("stg1map incmmap stg1").group(3) == "stg1"
    fixture = {"maps": [{"id": "map", "address": 65536}],
        "enemies": [{"id": "foo", "path_id": 3, "address": 999}],
        "required": {"map_ids": ["map"], "enemy_ids": ["foo"]}}
    assert compare(fixture, {"map_ids": ["MAP"], "enemy_ids": ["0x3"]})["complete"]
    assert compare(fixture, {"map_commands":[65536], "path_commands":[3, 10]})["complete"]
    assert not compare(fixture, {"map_ids": [], "enemy_ids": ["unknown"]})["complete"]


def main():
    root = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--source", type=Path, default=root / "upstream-ultrastarfox2" / "SF2")
    parser.add_argument("--symbols", type=Path, default=root / "assets" / "symbols" / "starfox2.txt")
    parser.add_argument("--observed", type=Path, help="Compare a dynamic observation JSON file")
    parser.add_argument("--summary", action="store_true", help="Print counts and coverage only")
    parser.add_argument("--self-test", action="store_true", help="Run small in-memory parser/checker checks")
    args = parser.parse_args()
    try:
        if args.self_test:
            self_test()
        data = inventory(args.source, args.symbols)
        if args.observed:
            data["coverage"] = compare(data, json.loads(args.observed.read_text(encoding="utf-8")))
        if args.summary:
            data = {key: data[key] for key in ("schema_version", "summary", "diagnostics", "coverage") if key in data}
        print(json.dumps(data, indent=2, sort_keys=True))
        return 1 if "coverage" in data and not data["coverage"]["complete"] else 0
    except (OSError, ValueError) as error:
        print(f"sf2_stress_inventory: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
