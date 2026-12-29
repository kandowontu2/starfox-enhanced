"""Filter native-mode experiments to existing PC/opcode pairs or exact source labels.

Retaining a new M/X variant never proves its reachability. Runtime native-mode,
opcode, PC and scheduler guards remain mandatory. Never edits generated code.
"""
import argparse
from collections import Counter, defaultdict
import hashlib
import json
from pathlib import Path
import re

import inventory_65816 as inv
import translate_65816 as translator


def source_opcode(item, meta):
    lines = Path(item["file"]).read_text(errors="replace").splitlines()
    for offset, original in enumerate(lines[item["line"] - 1:item["line"] + 12]):
        text = original.split(";", 1)[0].strip()
        if offset == 0:
            text = re.sub(r"^" + re.escape(item["name"]) + r"\b:?", "", text).strip()
        if not text or text.lower() in {"shorta", "longa", "shorti", "longi"}:
            continue  # Encoding declarations are not runtime M/X facts.
        parts = text.split(None, 1);name = parts[0].lower();operand = parts[1].strip() if len(parts) > 1 else ""
        if name != item["first_operation"]:
            return None
        codes = set()
        for entries in meta.values():
            for opcode, (length, mnemonic, form) in enumerate(entries):
                if mnemonic.lower() != name:
                    continue
                if ((not operand and not form) or (operand.startswith("#") and form.startswith("#"))
                    or (name == "jsr" and operand and not any(c in operand for c in "()[]") and form == "%X" and length == 3)):
                    codes.add(opcode)
        if len(codes) == 1:
            return next(iter(codes)), text
        return None
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("input", "generated", "metadata", "symbols", "output"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--source-root", type=Path, action="append", required=True)
    args = parser.parse_args()
    validation = Path(__file__).resolve().parents[1] / "build" / "validation"
    inputs = {p.resolve() for p in (args.input, args.generated, args.metadata, args.symbols)}
    outputs = (args.output.resolve(), args.output.with_suffix(args.output.suffix + ".json").resolve())
    if any(p in inputs or not p.is_relative_to(validation.resolve()) for p in outputs):
        parser.error("outputs must stay under build/validation, distinct from inputs")
    sha = lambda p: hashlib.sha256(p.read_bytes()).hexdigest()
    experiment = json.loads(args.input.read_text());meta = inv.metadata(args.metadata)
    if sha(args.metadata) != experiment["metadata_sha256"]:
        parser.error("instruction metadata does not match experiment")
    entries = translator.generated_entries(args.generated.read_text());compiled = translator.variant_keys(entries)
    pairs = {(pc, opcode) for pc, _, opcode in compiled}
    opnames = {entry[1].lower() for mode in meta.values() for entry in mode} | {"jsl", "jml"}
    code, _, _, _ = inv.source_inventory(args.source_root, inv.symbols(args.symbols), opnames)
    labels = defaultdict(list)
    for item in code:
        if item.get("inactive") or item["conditional"]:
            continue
        for pc in item["addresses"]:labels[pc].append(item)
    retained, rejected, reasons, exceptions = [], Counter(), Counter(), {}
    for row in experiment["rows"]:
        pc, width, opcode = (int(v, 16) for v in row[:3])
        if (pc, width, opcode) in compiled:
            rejected["already_compiled_variant"] += 1;continue
        if (pc, opcode) in pairs:
            reasons["existing_pc_opcode_pair"] += 1;retained.append(row);continue
        proof = None
        for item in labels[pc]:
            match = source_opcode(item, meta)
            if match and match[0] == opcode:
                proof = {"pc": f"{pc:06x}", "opcode": f"{opcode:02x}", "symbol": item["name"],
                         "file": item["file"], "line": item["line"], "operation": match[1],
                         "source_sha256": sha(Path(item["file"]))};break
        if proof:
            exceptions[pc, opcode] = proof;reasons["exact_source_label_opcode"] += 1;retained.append(row)
        else:rejected[row[7]] += 1
    receipt = {"schema": 1, "status": "filtered guarded native mode coverage; NOT a reachability proof",
               "input": {"path": str(args.input), "sha256": sha(args.input)},
               "generated": {"path": str(args.generated), "sha256": sha(args.generated)},
               "compiled_variants": len(compiled), "input_variants": len(experiment["rows"]),
               "retained_new_variants": len(retained), "retained_by_reason": dict(reasons),
               "rejected_by_boundary": dict(rejected), "source_label_exceptions": list(exceptions.values()),
               "runtime_contract": experiment["semantic_contract"],
               "native_only": True, "original_frontier_unresolved": experiment["frontier_unresolved_control"],
               "input_unresolved": experiment["unresolved"]}
    args.output.write_text("".join(" ".join(map(str, row[:5])) + "\n" for row in retained))
    args.output.with_suffix(args.output.suffix + ".json").write_text(json.dumps(receipt, indent=2) + "\n")
    print(json.dumps({k: receipt[k] for k in ("compiled_variants", "input_variants", "retained_new_variants", "retained_by_reason", "rejected_by_boundary")}, indent=2))


if __name__ == "__main__":
    main()
