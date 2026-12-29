"""Join source anchors with in-memory cartridge metadata; never read/write ROM bytes."""
import argparse
from collections import Counter
import hashlib
import json
from pathlib import Path

import inventory_65816 as inventory


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--audit", type=Path, required=True)
    parser.add_argument("--spans", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--cfg-roots", type=Path, required=True)
    args = parser.parse_args()
    for output in (args.output, args.cfg_roots):
        if not output.resolve().is_relative_to(Path("build/validation").resolve()): parser.error("Output outside validation")
    audit = json.loads(args.audit.read_text())
    approval = json.loads(Path("build/validation/active/argsfx-probe/macro-candidates-sf1-ex.json").read_text())
    compiled = inventory.generated(Path("src/simulation/translated_blocks.inl"))
    entries = {(game["game"].upper(), entry["pc"], entry["symbol"].upper()): (game, entry)
        for game in audit["games"] for entry in game["entries"]}
    counts, rows, gaps, cfg_roots, rom_hashes = Counter(), [], [], [], {}
    seen, done = 0, False
    for line in args.spans.read_text().splitlines():
        fields = line.split()
        if fields[:1] == ["ROM"]: rom_hashes[fields[1]] = fields[2];continue
        if fields[:1] == ["DONE"]:
            if done or int(fields[1]) != seen: raise ValueError("Incomplete entry metadata")
            done = True
            continue
        if done: raise ValueError("Record after metadata completion")
        if fields[:1] != ["ENTRY"]: raise ValueError("Unexpected metadata record")
        _, game, pc, source_pc, mx, opcode, length, mnemonic, span_hash, symbol_ok, symbol = fields
        seen += 1
        source, entry = entries[game, pc, symbol]
        operation = entry["first_operation"]
        proof = "direct source mnemonic"
        valid = operation == mnemonic.lower() or (operation, opcode) in {
            ("jsl", "22"), ("jml", "5c"), ("jml", "dc"), ("inc", "1a"), ("dec", "3a")}
        macro = None
        if not valid:
            pinned = approval["games"][game.lower()]
            for candidate in pinned["candidates"]:
                if candidate["name"] != operation or candidate.get("processor") != "65816": continue
                template = approval["templates"][candidate["template"]]
                first = template.get("instructions", [{}])[0]
                expected_file = pinned["files"][candidate["file"]]
                pinned_file = any(name.replace("\\", "/").endswith(expected_file["path"])
                    and digest == expected_file["sha256"] for name, digest in source["source_file_sha256"].items())
                if pinned_file and first.get("bytes") and int(first["length"]) == int(length):
                    valid = first["opcode"] == opcode and hashlib.sha256(bytes.fromhex(first["bytes"])).hexdigest() == span_hash
                    if valid: proof, macro = "pinned mode macro first instruction", candidate
                break
        if symbol_ok != "1" or not valid:
            gaps.append({"game": game, "pc": pc, "mx": mx, "symbol": symbol,
                "reason": "source mnemonic or pinned macro leaf differs from cartridge", "source_operation": operation,
                "actual_mnemonic": mnemonic, "opcode": opcode})
            counts[game + ":rejected"] += 1
            continue
        counts[game + ":validated"] += 1
        following = (int(pc, 16) & 0xff0000) | ((int(pc, 16) + int(length)) & 65535)
        if (int(pc, 16), int(mx, 16), int(opcode, 16)) not in compiled:
            rows.append({"game": game, "pc": pc, "mx": mx, "opcode": opcode, "next": f"{following:06x}",
                "length": int(length), "symbol": symbol, "source_rom_pc": source_pc,
                "encoded_span_sha256": span_hash, "file": entry["file"], "line": entry["line"],
                "source_file_sha256": source["source_file_sha256"][entry["file"]], "proof": proof,
                "mode_macro": macro, "entry_mode_is_runtime_proven": False})
        if mx in entry["source_declared_mx"]:
            cfg_roots.append(f"{game} {pc} {source_pc} {mx} {symbol}\n")
    if not rom_hashes or not seen or not done: raise ValueError("Missing metadata receipt")
    keys = sorted({(row["pc"], row["mx"], row["opcode"], row["next"]) for row in rows})
    args.output.write_text("".join(" ".join(key) + " 1\n" for key in keys))
    args.cfg_roots.write_text("".join(cfg_roots))
    result = {"schema": 1, "status": "guarded source-labelled first-instruction candidates; not whole-source closure",
        "rom_sha256": rom_hashes, "source_audit_sha256": hashlib.sha256(args.audit.read_bytes()).hexdigest(),
        "generated_sha256": hashlib.sha256(Path("src/simulation/translated_blocks.inl").read_bytes()).hexdigest(),
        "span_receipt_sha256": hashlib.sha256(args.spans.read_bytes()).hexdigest(), "counts": dict(counts),
        "variants": len(keys), "cfg_roots": len(cfg_roots), "rows": rows, "gaps": gaps,
        "limitations": ["All four native widths are safe typed first-instruction variants, not proven entry modes.",
            "Only source-declared widths seed follow-on CFG analysis; declarations alone are not runtime proofs.",
            "Mode macro validation covers the first instruction only.", "Manual native handlers are not subtracted.",
            "next is sequential, not an observed branch outcome. No operand bytes are emitted."]}
    args.output.with_suffix(args.output.suffix + ".json").write_text(json.dumps(result, separators=(",", ":")) + "\n")
    print(json.dumps({"variants": len(keys), "cfg_roots": len(cfg_roots), "counts": dict(counts)}))


if __name__ == "__main__": main()
