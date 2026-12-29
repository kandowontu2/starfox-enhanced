"""Export guarded CFG candidates and compressed provenance, without ROM operands."""
import argparse
from collections import Counter
import gzip
import hashlib
import json
from pathlib import Path

import inventory_65816 as inventory


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--inventory", type=Path, required=True)
    parser.add_argument("--entries", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if not args.output.resolve().is_relative_to(Path("build/validation").resolve()): parser.error("Output outside validation")
    generated = Path("src/simulation/translated_blocks.inl")
    compiled = inventory.generated(generated)
    entries = json.loads(args.entries.read_text())
    entry_rows = {(row["game"], int(row["pc"], 16), int(row["mx"], 16), row["symbol"]): row for row in entries["rows"]}
    nodes, roots, edges, gaps, counts, hashes = [], {}, [], [], Counter(), {}
    done, limited = None, False
    for line in args.inventory.read_text().splitlines():
        fields = line.split()
        if done is not None: raise ValueError("Record after CFG completion")
        kind = fields[0]
        if kind == "ROM": hashes[fields[1]] = fields[2]
        elif kind == "ROOT":
            _, root, game, pc, source, width, symbol = fields
            key = game, int(pc, 16), int(width, 16), symbol
            if key not in entry_rows: raise ValueError("Unvalidated source root: " + str(key))
            roots[int(root)] = entry_rows[key]
        elif kind == "NODE":
            _, game, root, pc, source, width, opcode, length, mnemonic, digest = fields
            row = [game, int(root), f"{int(pc,16):06x}", f"{int(source,16):06x}", f"{int(width,16):02x}",
                f"{int(opcode,16):02x}", int(length), mnemonic, digest]
            if row[1] not in roots or row[6] not in (1,2,3,4) or len(digest)!=64: raise ValueError("Invalid CFG instruction")
            nodes.append(row);counts[game + ":nodes"] += 1
        elif kind == "EDGE":
            _, game, root, pc, width, target, target_width, edge = fields
            edges.append([game, int(root), f"{int(pc,16):06x}", f"{int(width,16):02x}",
                f"{int(target,16):06x}", f"{int(target_width,16):02x}", edge])
        elif kind == "GAP":
            _, game, root, pc, width, gap = fields
            gaps.append([game, int(root), f"{int(pc,16):06x}", f"{int(width,16):02x}", gap])
            counts[game + ":gap:" + gap] += 1
        elif kind == "LIMIT": limited = True
        elif kind == "DONECFG": done = list(map(int, fields[1:]))
        else: raise ValueError("Unknown CFG metadata record")
    if done is None or done[:3] != [len(nodes), len(edges), len(gaps)]: raise ValueError("Incomplete CFG stream")
    if hashes != entries["rom_sha256"]: raise ValueError("Cartridge identity changed between passes")
    keys, candidates = set(), []
    covered = set()
    for row in nodes:
        game, root, pc, source, width, opcode, length, mnemonic, digest = row
        covered.add((game, pc, width))
        key = int(pc, 16), int(width, 16), int(opcode, 16)
        if key in compiled: continue
        following = (key[0] & 0xff0000) | ((key[0] + length) & 65535)
        keys.add((*key, following));candidates.append(row)
        counts[game + ":missing_variants"] += 1
    frontier = sorted({(game, target, width) for game, root, pc, old_width, target, width, kind in edges
        if (game, target, width) not in covered})
    args.output.write_text("".join(f"{pc:06x} {width:02x} {opcode:02x} {following:06x} 1\n"
        for pc, width, opcode, following in sorted(keys)))
    receipt = {"schema": 1, "status": "bounded source-anchored initial-image CFG candidates, not emitted-code closure",
        "rom_sha256": hashes, "generated_sha256": hashlib.sha256(generated.read_bytes()).hexdigest(),
        "inventory_sha256": hashlib.sha256(args.inventory.read_bytes()).hexdigest(),
        "entry_proof_sha256": hashlib.sha256(args.entries.read_bytes()).hexdigest(),
        "counts": dict(counts), "exported_union_variants": len(keys), "global_limit_reached": limited,
        "completion": done, "frontier_fields": ["game", "pc", "mx"], "frontier": frontier,
        "node_fields": ["game", "root", "pc", "source_rom_pc", "mx", "opcode", "length", "mnemonic", "encoded_span_sha256"],
        "nodes": nodes, "candidate_nodes": candidates, "roots": roots,
        "edge_fields": ["game", "root", "pc", "mx", "target", "target_mx", "kind"], "edges": edges,
        "unresolved_fields": ["game", "root", "pc", "mx", "kind"], "unresolved": gaps,
        "limitations": ["No continuation is assumed across returns, PLP, XCE, indirect transfers, interrupts or unknown call return widths.",
            "Entry widths are source encoding hints, not runtime reachability proofs.",
            "WRAM origins describe initial relocation images, not self-modified runtime bytes.",
            "The generated instruction must still guard its live fetched opcode and width; operands remain live.",
            "Manual native handlers and GSU source closure are not assessed.",
            "Sequential next values are not observed branch outcomes."]}
    sidecar = args.output.with_suffix(args.output.suffix + ".json.gz")
    with gzip.open(sidecar, "wt", encoding="utf-8") as stream: json.dump(receipt, stream, separators=(",", ":"))
    print(json.dumps({"variants": len(keys), "frontier": len(frontier), "limited": limited,
        "counts": dict(counts), "provenance_bytes": sidecar.stat().st_size}))


if __name__ == "__main__": main()
