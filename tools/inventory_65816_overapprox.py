"""Bounded native-mode candidate experiment, NOT a reachability/width proof.

The generated executor must retain its PC/opcode/MX guards, explicit E=1
rejection, live operands and instruction-boundary scheduler checks. This tool
never edits generated source. Unknown native returns may resume under any MX;
unknown addresses and emulation execution remain unresolved.
"""
import argparse
from collections import Counter, deque
import hashlib
import json
from pathlib import Path

import inventory_65816 as inv


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("rom", "metadata", "frontier", "generated", "output"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--max-nodes", type=int, default=16384)
    parser.add_argument("--max-variants", type=int, default=4096)
    parser.add_argument("--max-hops", type=int, default=64)
    parser.add_argument("--symbols", type=Path)
    parser.add_argument("--source-root", type=Path, action="append", default=[])
    parser.add_argument("--profile", type=Path, action="append", default=[])
    args = parser.parse_args()
    if not 1 <= args.max_nodes <= 262144 or not 1 <= args.max_variants <= 131072 or not 1 <= args.max_hops <= 256:
        parser.error("hard limits: 262144 nodes, 131072 variants and 256 hops")
    validation = Path(__file__).resolve().parents[1] / "build" / "validation"
    outputs = (args.output.resolve(), args.output.with_suffix(args.output.suffix + ".json").resolve())
    inputs = {p.resolve() for p in (args.rom, args.metadata, args.frontier, args.generated, *args.profile)}
    if args.symbols:inputs.add(args.symbols.resolve())
    if any(not p.is_relative_to(validation.resolve()) or p in inputs for p in outputs):
        parser.error("outputs must stay under build/validation, distinct from inputs")
    frontier = json.loads(args.frontier.read_text())
    maps = [(int(m["source"], 16), int(m["target"], 16), int(m["size"], 16), m["reason"])
            for m in frontier["relocations"]]
    image, meta = inv.Image(args.rom, maps), inv.metadata(args.metadata)
    sha = lambda p: hashlib.sha256(p.read_bytes()).hexdigest()
    if (hashlib.sha256(image.data[image.header:]).hexdigest() != frontier["rom_sha256"]
            or sha(args.metadata) != frontier["metadata_sha256"]):
        parser.error("frontier does not match ROM and instruction metadata")
    compiled = inv.generated(args.generated)
    compiled_pcs = {pc for pc, _, _ in compiled}
    source_operations, data_pcs, observed_pcs = {}, set(), set()
    if args.source_root and not args.symbols:
        parser.error("source boundary evidence requires --symbols")
    if args.symbols:
        opnames = {entry[1].lower() for entries in meta.values() for entry in entries} | {"jsl", "jml"}
        code, data, _, _ = inv.source_inventory(args.source_root, inv.symbols(args.symbols), opnames)
        for item in code:
            if item.get("inactive") or item["conditional"]:continue
            operation = {"jsl": "jsr", "jml": "jmp"}.get(item["first_operation"], item["first_operation"])
            if operation in inv.RUNTIME_MODES:continue
            for pc in item["addresses"]:source_operations.setdefault(pc, set()).add(operation)
        data_pcs = {pc for item in data if not item.get("inactive") and not item["conditional"] for pc in item["addresses"]}
    for profile in args.profile:
        for line in profile.read_text().splitlines():
            pc, _, opcode, _, _ = line.split();pc, opcode = int(pc, 16), int(opcode, 16)
            try:
                if image.byte(pc) == opcode:observed_pcs.add(pc)
            except ValueError:pass
    boundary_counts = Counter()

    def boundary(pc, width, opcode):
        mnemonic = meta[width][opcode][1].lower()
        source_match = mnemonic in source_operations.get(pc, ())
        label = ("observed_sf2_pc" if pc in observed_pcs else "source_label_opcode_match" if source_match
                 else "source_data_label_only" if pc in data_pcs else "other_compiled_pc_only" if pc in compiled_pcs
                 else "unknown_boundary")
        boundary_counts[label] += 1
        if pc in data_pcs and (source_match or pc in observed_pcs):boundary_counts["code_data_alias_overlap"] += 1
        return label
    frontier_control = Counter(kind for _, _, kind, _, trusted in frontier["unresolved"]
                               if trusted and kind in {"indirect_call", "indirect_jump", "rti_target_and_status", "native_emulation_transition"})
    queue, scheduled, seen, roots, rows, gaps = deque(), set(), set(), [], [], Counter()

    def push(pc, width, root, hops):
        if (pc, width) in scheduled:
            return
        if hops > args.max_hops or len(scheduled) >= args.max_nodes * 4:
            gaps["hop_cap" if hops > args.max_hops else "queued_node_cap"] += 1
            return
        scheduled.add((pc, width));queue.append((pc, width, root, hops))

    for pc, width, kind, detail, trusted in frontier["unresolved"]:
        if not trusted or kind not in {"unknown_call_return_width", "unknown_status", "indirect_call"}:
            continue
        pc, width = int(pc, 16), int(width, 16)
        opcode, _, following = inv.decode(image, meta, pc, width)
        if opcode not in {0x20, 0x22, 0xfc, 0x28}:
            continue
        root = len(roots)
        roots.append({"pc": f"{pc:06x}", "input_mx": f"{width:02x}", "kind": kind,
                      "detail": detail, "resume": f"{following:06x}",
                      "assumption": "possible native fallthrough; all four MX; E=1 excluded"})
        if opcode != 0x28:
            gaps["unknown_callee_may_return_emulation"] += 1
        for output in inv.WIDTHS:
            push(following, output, root, 0)
    while queue and len(seen) < args.max_nodes and len(rows) < args.max_variants:
        pc, width, root, hops = queue.popleft();seen.add((pc, width))
        try:
            opcode, operand, following = inv.decode(image, meta, pc, width)
        except ValueError:
            gaps["unmapped_code"] += 1;continue
        next_pc, edges = following, []
        if opcode in inv.RETURNS:
            next_pc = pc;gaps["runtime_return_target"] += 1
        elif opcode in inv.INDIRECT:
            next_pc = pc;gaps["indirect_call" if opcode == 0xfc else "indirect_jump"] += 1
            if opcode == 0xfc:
                edges = [(following, w) for w in inv.WIDTHS]
        elif opcode in {0x00, 0x02, 0xdb}:
            next_pc = pc;gaps["software_interrupt_or_stop"] += 1
        elif opcode in {0x20, 0x22}:
            next_pc = operand if opcode == 0x22 else (pc & 0xff0000) | operand
            edges = [(next_pc, width), *((following, w) for w in inv.WIDTHS)]
        elif opcode in {0x4c, 0x5c}:
            next_pc = operand if opcode == 0x5c else (pc & 0xff0000) | operand
            edges = [(next_pc, width)]
        elif opcode in inv.CONDITIONAL | {0x80, 0x82}:
            target = inv.branch_target(pc, following, opcode, operand);edges = [(target, width)]
            if opcode in inv.CONDITIONAL:edges.append((following, width))
            else:next_pc = target
        elif opcode in {0x28, 0xfb}:
            edges = [(following, w) for w in inv.WIDTHS]
            if opcode == 0xfb:gaps["possible_emulation_mode_not_exported"] += 1
        else:
            output = width & ~(operand & 0x30) if opcode == 0xc2 else width | (operand & 0x30) if opcode == 0xe2 else width
            edges = [(following, output)]
        if (pc, width, opcode) not in compiled:
            rows.append([f"{pc:06x}", f"{width:02x}", f"{opcode:02x}", f"{next_pc:06x}", 1, root, hops, boundary(pc, width, opcode)])
        for dest, output in edges:push(dest, output, root, hops + 1)
    receipt = {"schema": 1, "status": "guarded native overapproximation; NOT proven reachable/exact widths",
               "semantic_contract": "PC/opcode/MX/native-mode guards; live operands; scheduler exits unchanged",
               "frontier": {"path": str(args.frontier), "sha256": sha(args.frontier)},
               "rom_sha256": frontier["rom_sha256"], "metadata_sha256": frontier["metadata_sha256"],
               "generated_sha256": sha(args.generated), "compiled_variants": len(compiled),
               "new_variants": len(rows), "visited_nodes": len(seen), "queued_nodes": len(queue),
               "queue_drained": not queue,
               "node_cap": args.max_nodes, "variant_cap": args.max_variants, "hop_cap": args.max_hops,
               "node_cap_hit": bool(queue) and len(seen) >= args.max_nodes,
               "variant_cap_hit": bool(queue) and len(rows) >= args.max_variants,
               "truncated": bool(queue or gaps["hop_cap"] or gaps["queued_node_cap"]),
               "boundary_evidence": dict(boundary_counts),
               "boundary_evidence_contract": "PC evidence only; candidate M/X remains unproven. No assembly listing used; unlabeled decoded PCs remain unknown.",
               "boundary_profiles": [{"path": str(p), "sha256": sha(p)} for p in args.profile],
               "boundary_symbols": {"path": str(args.symbols), "sha256": sha(args.symbols)} if args.symbols else None,
               "unresolved": dict(gaps), "frontier_unresolved_control": dict(frontier_control), "roots": roots,
               "fields": ["pc", "mx", "opcode", "next", "weight", "root", "hops", "boundary_evidence"], "rows": rows}
    args.output.write_text("".join(" ".join(map(str, row[:5])) + "\n" for row in rows))
    args.output.with_suffix(args.output.suffix + ".json").write_text(json.dumps(receipt, separators=(",", ":")) + "\n")
    print(json.dumps({k: receipt[k] for k in ("compiled_variants", "new_variants", "visited_nodes", "queued_nodes", "truncated", "boundary_evidence", "unresolved")}, indent=2))


if __name__ == "__main__":
    main()
