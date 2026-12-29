"""Run headless SF2 campaigns and fork controller sweeps from clean replays.

Example: python tools/stress_starfox2.py path/to/starfox2_encounter_check
Use --rotations 1 --stride 0 for a shorter pass. Repeat --replay for alternate
routes. JSON goes to stdout. No batteries, screenshots or states are saved.
Exit 1 indicates a failed check, 2 incomplete coverage, 0 all targets observed.
"""
import argparse
import json
from pathlib import Path
import subprocess
import sys

import sf2_stress_inventory as inventory


def fields(line):
    return dict(token.split("=", 1) for token in line.split() if "=" in token)


def failed_branches(receipt, routes):
    """Read a snapshot, even when the original long sweep is still writing."""
    selected = set()
    with receipt.open(encoding="utf-8") as stream:
        for line in stream:
            if not line.endswith("\n"):
                break  # The writer hasn't finished this observation yet.
            record = json.loads(line)["run"]
            if not record.get("error") or not record["battle"]:
                continue
            route = record["route"]
            if route not in routes:
                raise ValueError(f"Missing replay for {route}. Supply it with --replay")
            selected.add((routes[route], record["battle"], record["rotation"], record["offset"]))
    return sorted(selected)


def run(args, replay, battle=0, rotation=0, offset=0):
    cmd = [args.checker, args.rom, args.symbols, replay, str(battle),
           str(rotation), str(args.duration), "--native", str(offset)]
    result = {"route": replay.name, "battle": battle, "rotation": rotation,
              "offset": offset, "encounters": [], "samples": []}
    print(replay.name, battle, rotation, offset, file=sys.stderr, flush=True)
    try:
        proc = subprocess.run(cmd, capture_output=True, text=True, timeout=args.timeout)
    except subprocess.TimeoutExpired:
        return dict(result, error="timeout"), {}
    trace = {}
    for line in proc.stdout.splitlines():
        if line.startswith("{"):
            trace = json.loads(line)
        elif line.startswith("battle="):
            result["encounters"].append({k: int(v) for k, v in fields(line).items()})
        elif line.startswith("sf2-encounter-stress "):
            sample = fields(line)
            for key in ("headings", "cells"):
                sample[key] = [int(x) for x in sample[key].split(",") if x]
            result["samples"].append(sample)
        elif line.startswith("stress-summary "):
            result["summary"] = {k: int(v) for k, v in fields(line).items()}
    if proc.returncode or not trace or not result.get("summary"):
        result["error"] = proc.stderr.strip()[-500:] or f"bad report, exit {proc.returncode}"
    elif len(result["samples"]) != (1 if battle else len(result["encounters"])):
        result["error"] = "encounter accounting mismatch"
    elif battle and result["summary"]["branch_duration"] != args.duration:
        result["error"] = "incomplete sweep"
    return result, trace


def branches(baseline, args):
    for entry, sample in zip(baseline["encounters"], baseline["samples"]):
        length = int(sample["encounter_observations"])
        last = max(0, length - args.duration)
        offsets = set(range(0, last + 1, args.stride)) | {last} if args.stride else {0}
        for offset in sorted(offsets):
            for rotation in range(args.rotations):
                yield entry["battle"], (rotation + entry["battle"] - 1) % 8, offset


def main():
    root = Path(__file__).resolve().parents[1]
    upstream = root / "upstream-ultrastarfox2"
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("checker", type=Path)
    parser.add_argument("--rom", type=Path, default=upstream / "SF2.SFC")
    parser.add_argument("--source", type=Path, default=upstream / "SF2")
    parser.add_argument("--symbols", type=Path, default=upstream / "SYMBOLS.TXT")
    parser.add_argument("--replay", type=Path, action="append")
    parser.add_argument("--battle", type=int, action="append",
                        help="Run only this 1-based encounter, repeatable, skipping the baseline")
    parser.add_argument("--offset", type=int, action="append",
                        help="Start this many slices into selected battles, repeatable")
    parser.add_argument("--rotations", type=int, choices=range(1, 9), default=8)
    parser.add_argument("--stride", type=int, default=768)
    parser.add_argument("--duration", type=int, default=768)
    parser.add_argument("--timeout", type=int, default=600)
    parser.add_argument("--progress", type=Path,
                        help="Create a new JSON-lines receipt with per-run observations")
    parser.add_argument("--retry", type=Path,
                        help="Repeat failed controller branches from an earlier progress receipt")
    args = parser.parse_args()
    args.checker = args.checker.resolve()
    if args.retry and (args.battle or args.offset or args.rotations != 8 or args.stride != 768):
        parser.error("--retry takes battle, offset and rotation from the receipt")
    if args.stride < 0 or not 768 <= args.duration <= 180000 or args.timeout < 1:
        parser.error("Invalid stride, duration or timeout")
    if any(i < 1 for i in args.battle or []) or (args.offset and not args.battle) or any(
            not 0 <= n < 180000 for n in args.offset or []):
        parser.error("Use positive battle IDs and nonnegative offsets with --battle")
    data = inventory.inventory(args.source, args.symbols)
    observations = {"map_commands": set(), "path_commands": set()}
    runs = []
    areas = {}
    if args.progress:
        args.progress.touch(exist_ok=False)

    def collect(replay, *branch):
        result, trace = run(args, replay, *branch)
        runs.append(result)
        if args.progress:
            delta = {k: sorted(set(trace.get(k, [])) - seen) for k, seen in observations.items()}
            with args.progress.open("a", encoding="utf-8") as stream:
                stream.write(json.dumps({"run": result, "new_commands": delta}) + "\n")
        for key, values in observations.items():
            values.update(trace.get(key, []))
        for index, sample in enumerate(result["samples"]):
            entry = result["encounters"][-1 if branch else index]
            key = f'{entry["difficulty"]}/{entry["stage"]}/{entry["mission"]}'
            area = areas.setdefault(key, {"headings": set(), "cells": set()})
            for name in area:
                area[name].update(sample[name])
        return result

    campaign = root / "tests/fixtures/starfox2-campaign.txt"
    alternate_route = root / "tests/fixtures/starfox2-difficulty1-entry.txt"
    if args.retry:
        routes = args.replay or [campaign, alternate_route]
        by_name = {path.name: path for path in routes}
        if len(by_name) != len(routes):
            parser.error("Replay names must be unique for --retry")
        retry = failed_branches(args.retry, by_name)
        if not retry:
            parser.error("No completed failed branches in this receipt")
        for replay, battle, rotation, offset in retry:
            result = collect(replay, battle, rotation, offset)
            if replay.name == alternate_route.name and (not result["encounters"]
                    or result["encounters"][0]["difficulty"] != 1):
                result.setdefault("error", "alternate difficulty was not reached")
    for replay in ([] if args.retry else args.replay or [campaign]):
        if args.battle:
            for battle in args.battle:
                for offset in args.offset or [0]:
                    for rotation in range(args.rotations):
                        collect(replay, battle, (rotation + battle - 1) % 8, offset)
            continue
        baseline = collect(replay)
        for branch in branches(baseline, args):
            collect(replay, *branch)
    if not args.retry and not args.replay and not args.battle:
        # This transcript ends at the first controllable frame. It is not a
        # victory route and must never be evaluated as one.
        for rotation in range(args.rotations):
            alternate = collect(alternate_route, 1, rotation)
            if not alternate["encounters"] or alternate["encounters"][0]["difficulty"] != 1:
                alternate["error"] = "alternate difficulty was not reached"
    coverage = inventory.compare(data, {k: sorted(v) for k, v in observations.items()})
    sections = {}
    for record in data["maps"]:
        if record["active"]:
            sections[record["id"]] = {s["id"]: s["address"] in observations["map_commands"]
                                       for s in record["sections"]}
    failed = sum("error" in r for r in runs)
    print(json.dumps({"failures": failed, "runs": runs, "coverage": coverage,
                      "stage_key": "difficulty/stage/mission",
                      "section_fetches": sections, "observed_stage_missions": areas},
                     default=sorted, indent=2))
    if failed:
        return 1
    return 0 if (not args.battle and not args.retry and coverage["complete"]
                 and all(all(m.values()) for m in sections.values())) else 2


if __name__ == "__main__":
    raise SystemExit(main())
