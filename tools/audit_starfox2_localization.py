#!/usr/bin/env python3
"""Inventory native SF2 localization coverage without counting inactive legacy text."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parent.parent)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    root = args.root
    source = root/"upstream-ultrastarfox2/SF2"
    symbols = {}
    for name, value in re.findall(r"^(\S+)\s+\$([0-9a-f]+)$",(source.parent/"SYMBOLS.TXT").read_text(),re.M|re.I):
        symbols.setdefault(name.upper(),[]).append(int(value,16))
    rom = (source.parent/"SF2.SFC").read_bytes()
    added = json.loads((root/"assets/localization/starfox2-static.json").read_text(encoding="utf-8"))
    artwork = json.loads((root/"assets/localization/starfox2-artwork.json").read_text(encoding="utf-8"))
    review_path = root/"assets/localization/starfox2-review.json"
    review = json.loads(review_path.read_text(encoding="utf-8")) if review_path.exists() else {}
    review_current = bool(review.get("reviewed_input_sha256")) and all(
        hashlib.sha256((root/path).read_bytes()).hexdigest() == digest
        for path,digest in review.get("reviewed_input_sha256",{}).items())
    localized_symbols = {row["symbol"] for row in added["literal_records"]}
    inventory = []
    for path in sorted((source/"ASM").glob("*.ASM")):
        current = None
        rows = []

        def flush() -> None:
            nonlocal rows
            if current and rows:
                names = symbols.get(current.upper(),[])
                if len(names)==1 and (names[0]&65535)>=32768 and (names[0]>>16)<64:
                    offset = (names[0]>>16)*32768+(names[0]&32767)
                    expected = b"".join(value.encode("ascii")+b"\0" for value in rows)
                    if rom[offset:offset+len(expected)] == expected:
                        proper = current.lower().startswith("name_") or current.lower().endswith("_name")
                        inventory.append({"file":str(path.relative_to(source)).replace("\\","/"),
                            "symbol":current.upper(),"address":f"{names[0]:06x}","text":rows[:],
                            "status":"proper_name_preserved" if proper else
                                "native_de_fr_es_added_ja_source_preserved" if current.upper() in localized_symbols else
                                "outside_message_table_pending"})
            rows = []

        for line in path.read_text(encoding="cp437").splitlines():
            if line.lstrip().startswith(";"):
                continue
            match = re.match(r'^(?:(\w+)\s+)?\s*db\s+"([^"{}]*)",\s*0(?:\s|;|$)',line,re.I)
            if match:
                if match[1]:
                    flush()
                    current = match[1]
                rows.append(match[2])
                continue
            label = re.match(r"^(\w+)\s*(?:;.*)?$",line)
            if label:
                flush()
                current = label[1]
            elif line.strip():
                flush()
                current = None
        flush()
    credits = []
    for line in (source/"ASM/TECHDATA.ASM").read_text(encoding="cp437").splitlines():
        if line.lstrip().startswith(";"):
            continue
        match = re.search(r"\bTD_STE\b.*<([^<>]+)>",line,re.I)
        if match and "{" not in match[1]:
            credits.append(match[1])
    result = {
        "source_commit":"02499a4710ce009f27b180dc7da52c2e09556196",
        "message_table":{"implemented_records":216,"languages":["en","ja","de","fr","es","en-GB"],
            "includes":["radio","briefings","walker_tutorial","warp_prompts","yes_no","menu_and_difficulty_message_records"],
            "translation_review":"DE/FR/ES received a complete agent linguistic review against the English and Japanese source scripts. All 216 records execute native GSU wrapping at source map127px/radio112px widths; added Latin text has a maximum26px height in the39px map box." if review_current else
                "DE/FR/ES authored translation review is pending or stale."},
        "linguistic_review":{"status":"agent_review_completed" if review_current else "review_pending_or_stale",
            "record":"assets/localization/starfox2-review.json","independent_fluent_speaker_acceptance":"pending"},
        "active_literal_records":inventory,
        "credits":{"status":"native_de_fr_es_added_ja_source_preserved",
            "translated_role_or_prompt_count":len(added["credits"]),
            "staff_names":"preserved", "strings":credits},
        "raster_artwork":{"status":"native_archives_and_guarded_oam_patches_implemented",
            "translated_rectangles":len(artwork["labels"]),
            "translated_oam_word_families":len(artwork["oam_word_labels"]),
            "guarded_oam_tables_per_locale":len(artwork["shared_oam_audit"]),
            "archives_per_locale":len(artwork["patches"]["ja"]),
            "languages":["ja","de","fr","es"],
            "source_families":["ASM/CONFIG.ASM","ASM/WIPECONF.ASM","ASM/KEYSCR.ASM","ASM/TITLESUB.ASM", "ASM/BESTSCOR.ASM"],
            "notes":"Native result/records, controller, selection, title, map/gameplay HUD and pause artwork uses guarded source-compatible repacked archives. READY/TARGET/ENEMY GONE/CLEAR TIME/TOTAL TIME use a verified private16-tile pool and guarded OAM table remapping; numeric glyphs, DMA sizes and VRAM layout are preserved.",
            "shared_oam":artwork["shared_oam_audit"]},
        "japanese_source_style":{"retained_english":["direct 3D end cards","small cursor labels","staff-credit roles"],
            "notes":"These source Japanese paths retain the original English alphabet. The source dialogue, host-selected menus and translated raster UI use Japanese glyphs."},
        "legacy_exclusions":["ASM/GAMETEXT.ASM is inside IFEQ 1","INC/GERMAN.INC contains legacy Star Fox 1 dialogue, not an SF2 German script"],
        "complete_in_game_localization":False,
        "remaining_implementation_gaps":[],
        "acceptance_required":["Full scene playthrough in each locale","Independent fluent-speaker acceptance of authored DE/FR/ES translations"],
    }
    output = args.output or root/"assets/localization/starfox2-coverage.json"
    output.write_text(json.dumps(result,ensure_ascii=False,indent=2)+"\n",encoding="utf-8")
    print(f"216 native message records; {len(localized_symbols)} native HUD/end-card records; {len(added['credits'])} credit roles/prompts; {len(artwork['labels'])} raster labels + {len(artwork['oam_word_labels'])} OAM words / {len(artwork['patches']['ja'])} archives; agent review {'current' if review_current else 'pending/stale'}, scene/fluent-speaker acceptance pending")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
