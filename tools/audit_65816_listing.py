"""Audit assembler instruction metadata against LoROM and native C++ entries.

Exact spans are the default. Optional opcode-only bindings are optimization
candidates, not proof of instruction boundaries, reachability or closure.
Raw listings and cartridge bytes are never written by this tool.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re

from translate_65816 import generated_entries, variant_keys


def digest(data):
    return hashlib.sha256(data).hexdigest()


def section_mappings(provenance, rom_size):
    mappings = provenance.get("section_mappings", [])
    if not isinstance(mappings, list):raise ValueError("Section mappings must be a list")
    for index, section in enumerate(mappings):
        if not isinstance(section, dict):raise ValueError("Section mapping must be an object")
        start, end, physical = (section.get(k) for k in ("logical_start", "logical_end", "physical_start"))
        proof = section.get("proof", {})
        if not isinstance(proof, dict):raise ValueError("Section mapping proof must be an object")
        if (any(type(v) is not int for v in (start, end, physical))
                or not 0 <= start < end <= 0x1000000 or physical < 0
                or physical + end - start > rom_size
                or section.get("source_proved") is not True
                or proof.get("assertions_verified") is not True
                or not isinstance(proof.get("source_file"), str) or not proof.get("source_file")
                or type(proof.get("source_line")) is not int or proof["source_line"] < 1
                or not re.fullmatch(r"[0-9a-f]{64}", proof.get("source_sha256", ""))):
            raise ValueError("Invalid or unproved logical/physical section mapping")
        if any(start < previous["logical_end"] and previous["logical_start"] < end
               for previous in mappings[:index]):
            raise ValueError("Ambiguous overlapping logical section mappings")
    return mappings


def audit(records, provenance, rom, generated, opcode_guarded_candidates=False):
    direct_subset = (provenance.get("direct_instruction_metadata_complete") is True
                     and provenance.get("assembly_complete") is True
                     and provenance.get("final_macro_depth") == 0)
    if ((provenance.get("complete") is not True and not direct_subset)
            or provenance.get("error") is not None
            or provenance.get("base_inputs_unchanged") is not True
            or provenance.get("forbidden_artifacts")):
        raise ValueError("Assembler metadata pass is incomplete or isolation was not verified")
    if not any(re.search(r"(?<!\d)0 Error\(s\)", line)
               for line in provenance.get("assembler_summaries", [])):
        raise ValueError("Missing successful assembler summary")
    expected = provenance.get("counts", {}).get("direct_instructions")
    if type(expected) is not int or not records or expected != len(records):
        raise ValueError("Direct instruction count does not match metadata")
    mappings = section_mappings(provenance, len(rom))
    known = variant_keys(generated_entries(generated.replace("\r\n", "\n")))
    verified, guarded, selected, rejected, missing = set(), set(), set(), [], set()
    exact_missing, guarded_missing, bindings = set(), set(), []
    for row in records:
        if row.get("architecture") != "65816":
            raise ValueError("Only 65816 instruction metadata is accepted")
        pc, physical, opcode, size = (row[key] for key in
            ("logical_address", "physical_address", "opcode", "length"))
        if any(type(value) is not int for value in (pc, physical, opcode, size)):
            raise ValueError("Instruction metadata must use integer fields")
        if (not 0 <= pc <= 0xffffff or not 0 <= opcode <= 255 or not 1 <= size <= 4
                or (pc & 0xffff) + size > 0x10000 or physical + size > len(rom)):
            raise ValueError("Instruction is outside the supported address/span bounds")
        sections = [s for s in mappings if s["logical_start"] <= pc and pc + size <= s["logical_end"]]
        if sections:
            section = sections[0]
            if physical != section["physical_start"] + pc - section["logical_start"]:
                raise ValueError("Instruction disagrees with source-proved section mapping")
            mapping = section.get("id", "source_section")
        elif ((pc & 0xffff) >= 0x8000 and pc >> 16 < 0x7e
              and physical == (pc >> 16) * 0x8000 + (pc & 0x7fff)):
            mapping = "lorom"
        else:
            raise ValueError("Instruction has no verified logical/physical ROM mapping")
        if not re.fullmatch(r"[0-9a-f]{64}", row.get("encoded_span_sha256", "")):
            raise ValueError("Listed instruction span SHA256 is required")
        span = rom[physical:physical + size]
        if row.get("opcode_matches_rom") is not True or not span or span[0] != opcode:
            rejected.append({"pc": pc, "reason": "mapped ROM opcode does not match"})
            continue
        exact = row.get("encoded_span_matches_rom") is True and row["encoded_span_sha256"] == digest(span)
        if not exact and not opcode_guarded_candidates:
            rejected.append({"pc": pc, "reason": "listed instruction span is not verified against ROM"})
            continue
        key = pc, opcode
        if key in selected:
            raise ValueError("Duplicate instruction start/opcode")
        selected.add(key)
        (verified if exact else guarded).add(key)
        bindings.append({"pc": pc, "opcode": opcode, "kind": "exact_span" if exact else "opcode_guarded_candidate", "mapping": mapping})
        # All four native M/X states are guarded independently at execution.
        # Declaration width does not prove runtime width, so never infer it.
        for width in (0, 0x10, 0x20, 0x30):
            if (pc, width, opcode) not in known:
                missing.add((pc, width, opcode))
                (exact_missing if exact else guarded_missing).add((pc, width, opcode))
    rows = [f"{pc:06x} {width:02x} {op:02x} {pc:06x} 1\n"
            for pc, width, op in sorted(missing)]
    return {"listed_instructions": len(records), "verified_instruction_starts": len(verified),
            "opcode_guarded_candidate_starts": len(guarded),
            "opcode_guarded_candidates_enabled": opcode_guarded_candidates,
            "exact_span_missing_native_variants": len(exact_missing),
            "opcode_guarded_missing_native_variants": len(guarded_missing),
            "binding_provenance": bindings,
            "runtime_contract": {"native_only": True, "emulation_modes_exported": False, "mx_states": [0, 16, 32, 48], "next_pc": "same as candidate PC; single instruction", "operands": "live bus", "listed_length_used_for_execution": False, "listed_timing_used_for_execution": False, "boundary_guards": ["actual PC dispatch", "fetched opcode", "actual native M/X", "owned interrupt-delivery condition", "breakpoints", "host IRQ/stops/slice"]},
            "input_inventory_complete": provenance.get("complete") is True,
            "rejected_instructions": rejected, "missing_native_variants": len(missing),
            "all_verified_native_variants_present": not exact_missing,
            "all_selected_native_variants_present": not missing,
            "whole_program_closure": False,
            "limitations": ["Opcode-only candidates do not prove source boundaries or coverage." if opcode_guarded_candidates else "Only confirmed exact instruction spans are included.",
                            "Unexpanded macros and other banks require separate inventory.",
                            "Emulation-mode execution and reachability are not proved."]}, rows


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--instructions", type=Path, required=True)
    parser.add_argument("--provenance", type=Path, required=True)
    parser.add_argument("--rom", type=Path, required=True)
    parser.add_argument("--generated", type=Path, default=Path("src/simulation/translated_blocks.inl"))
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--missing-tsv", type=Path)
    parser.add_argument("--opcode-guarded-candidates", action="store_true", help="also export classified opcode-only native candidates; not a coverage proof")
    args = parser.parse_args()
    raw = args.instructions.read_bytes()
    provenance = args.provenance.read_bytes()
    rom = args.rom.read_bytes()
    generated = args.generated.read_bytes()
    result, rows = audit([json.loads(line) for line in raw.splitlines() if line.strip()],
                         json.loads(provenance), rom, generated.decode(), args.opcode_guarded_candidates)
    result["inputs"] = {"instructions": digest(raw), "provenance": digest(provenance),
                        "rom": digest(rom), "generated": digest(generated)}
    args.output.write_text(json.dumps(result, indent=2) + "\n")
    if args.missing_tsv:
        args.missing_tsv.write_text("".join(rows))
        args.missing_tsv.with_suffix(args.missing_tsv.suffix + ".json").write_text(
            json.dumps({"status": "Guarded native-mode candidates; not a boundary/reachability/whole-program proof",
                        "inputs": result["inputs"], "rows": len(rows), "runtime_contract": result["runtime_contract"],
                        "opcode_guarded_candidates_enabled": args.opcode_guarded_candidates,
                        "binding_provenance": result["binding_provenance"]}, indent=2) + "\n")
    print(json.dumps({key: result[key] for key in
          ("listed_instructions", "verified_instruction_starts", "missing_native_variants")}))


if __name__ == "__main__":
    main()
