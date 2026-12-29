#!/usr/bin/env python3
"""Import SF2's real scripts and generate bounded native message/font overlays."""
from __future__ import annotations

import argparse
import csv
import hashlib
import json
from pathlib import Path
import re
import struct
import sys
import unicodedata

sys.path.insert(0, str(Path(__file__).resolve().parent))
from generate_localization_font import parse_bdf

ROW = re.compile(r"^\s*MSG\s+<([^ ]+)\s+([^ ]+)\s+(.*)>\s*$", re.I)
MAP = re.compile(r'^0x([0-9a-f]+)\s*=\s*"([^"]+)"', re.I | re.M)


def script(path: Path) -> list[dict]:
    rows = []
    for line in path.read_text(encoding="utf-8-sig").splitlines():
        match = ROW.fullmatch(line)
        if match:
            speaker, kind, text = match.groups()
            rows.append({"speaker": speaker.lower(), "kind": kind.lower(), "tokens": text})
        elif re.match(r"^\s*MSG\s", line, re.I):
            raise ValueError(f"Unrecognized message in {path.name}: {line}")
    if len(rows) != 216:
        raise ValueError(f"Expected all 216 source messages in {path.name}")
    return rows


def plain(tokens: str) -> str:
    return re.sub(r"\[([^]]+)\]", lambda m: "" if m[1] == "NOSP" else m[1], tokens)


def mapping(path: Path) -> dict[int, str]:
    return {int(code, 16): text for code, text in MAP.findall(path.read_text(encoding="utf-8-sig"))}


def encode(text: str, table: dict[int, str]) -> bytes:
    reverse = {token: code for code, token in table.items()}
    keys = sorted(reverse, key=lambda token: (-len(token), token))
    output = bytearray()
    while text:
        token = next((key for key in keys if text.startswith(key)), None)
        if token is not None:
            output.append(reverse[token])
            text = text[len(token):]
        else:
            code = ord(text[0])
            if not 32 <= code < 127:
                raise ValueError(f"No native font mapping for {text[0]!r}")
            output.append(code)
            text = text[1:]
    if 0 in output:
        raise ValueError("Embedded message terminator")
    return bytes(output)


def old_glyph(font: bytes, code: int) -> tuple[int, list[list[int]]] | None:
    width, height, first, last, spacing, start = struct.unpack_from("<BBBBBH", font)
    if not first <= code <= last:
        return None
    index = font[7+code-first]
    if index == 255:
        return None
    packed = struct.unpack_from("<H", font, 7+last-first+1+index*2)[0]
    x, count = packed & 2047, packed >> 11
    rows = [[(font[start+y*width+(x+column)//8] >> (7-(x+column)%8)) & 1
             for column in range(count)] for y in range(height)]
    return count, rows


def native_latin_font(original: bytes, source_map: dict[int, str], texts: list[str],
                      glyphs: dict, compact: bool = False) -> tuple[bytes, dict[int, str]]:
    height = 8 if compact else 12
    first, last = original[2:4]
    accents = sorted({character for text in texts for character in text if ord(character) > 126})
    # English bigram tokens occur only in the 216 scripts being replaced.
    # Localized Latin scripts use ordinary letters instead, so those slots
    # can hold accents while every ASCII glyph and button icon stays valid.
    free = [code for code in range(128,last+1) if code not in source_map
            or (source_map[code].startswith("[") and len(plain(source_map[code])) == 2)]
    if len(accents) > len(free):
        raise ValueError("Native character map has no room for all accented letters")
    translated_map = dict(source_map)
    for code, character in zip(free, accents):
        translated_map[code] = character
    lookup, widths, images = bytearray(), [], []
    offset = 0
    for code in range(first, last+1):
        token = translated_map.get(code, chr(code) if code < 127 else None)
        previous = old_glyph(original, code)
        if code>=128 and token is not None and token.startswith("[") and len(plain(token))==2:
            # All English token-pair records are replaced. Dropping their
            # redundant glyphs leaves room to keep the original 12-row Latin
            # alphabet, instead of shrinking it to a different host font.
            lookup.append(255)
            continue
        if token is None and previous is None:
            lookup.append(255)
            continue
        preserve = token is None or token.startswith("[(") or token in ("[AR]", "[LE]", "[T)]", "[CT)]", "[RARR]", "[DPAD]") or (previous is not None and len(token)==1 and ord(token)<127)
        if compact and token is not None and not (token.startswith("[") and len(token)>1):
            value = plain(token)
            count = max(1,sum(glyphs[ord(character)][0] for character in value)-1)
            rows = [[0]*count for _ in range(height)]
            left = 0
            for character in value:
                step, bitmap = glyphs[ord(character)]
                for y,bits in enumerate(bitmap):
                    for x in range(min(step,count-left)):
                        rows[y][left+x] = int(bool(bits & (128>>x)))
                left += step
        elif preserve:
            if previous is None:
                lookup.append(255)
                continue
            count, rows = previous
            if compact:
                rows = [rows[y*len(rows)//height] for y in range(height)]
        else:
            value = plain(token)
            decomposed = unicodedata.normalize("NFD",value)
            marks={"\u0301":(0x20,0x40),"\u0300":(0x40,0x20),"\u0302":(0x40,0xa0),
                   "\u0308":(0xa0,0),"\u0303":(0x50,0xa0),"\u0327":(0x20,0x40)}
            base=old_glyph(original,ord(decomposed[0])) if len(decomposed)==2 else None
            if base and decomposed[1] in marks:
                count,body=base
                rows=[[0]*count for _ in range(12)]
                if decomposed[1]=="\u0327":
                    for y in range(10): rows[y]=body[y*12//10]
                    for y,bits in enumerate(marks[decomposed[1]]):
                        rows[10+y]=[int(bool(bits & (128>>x))) for x in range(count)]
                else:
                    for y,bits in enumerate(marks[decomposed[1]]):
                        rows[y]=[int(bool(bits & (128>>x))) for x in range(count)]
                    for y in range(10): rows[2+y]=body[y*12//10]
            else:
                advance = sum(glyphs[ord(character)][0] for character in value)
                count = max(1, advance-1)
                rows = [[0]*count for _ in range(12)]
                left = 0
                for character in value:
                    step, bitmap = glyphs[ord(character)]
                    for y, bits in enumerate(bitmap):
                        for x in range(min(step, count-left)):
                            rows[y+2][left+x] = int(bool(bits & (128 >> x)))
                    left += step
        if len(rows)!=height:
            raise ValueError(f"Unexpected native glyph height: {code:x} {token!r} {len(rows)} != {height}")
        if not 0 < count < 32 or offset+count > 2048:
            raise ValueError("Native font width table overflow")
        lookup.append(len(images))
        widths.append((count << 11) | offset)
        images.append(rows)
        offset += count
    row_bytes = (offset+7)//8
    if row_bytes > 255:
        raise ValueError("Native font bitmap stride overflow")
    start = 7+len(lookup)+len(widths)*2
    output = bytearray(struct.pack("<BBBBBH", row_bytes, height, first, last, 1, start))
    output.extend(lookup)
    output.extend(struct.pack("<"+"H"*len(widths), *widths))
    bitmap = bytearray(row_bytes*height)
    left = 0
    for rows in images:
        for y, row in enumerate(rows):
            for x, bit in enumerate(row):
                if bit:
                    column = left+x
                    bitmap[y*row_bytes+column//8] |= 128 >> (column%8)
        left += len(rows[0])
    output.extend(bitmap)
    if len(output) > len(original):
        raise ValueError(f"Localized font exceeds source slot: {len(output)} > {len(original)}")
    return bytes(output), translated_map


def literal(data: bytes) -> str:
    return '"'+''.join(f"\\x{byte:02x}" for byte in data)+'"'


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parent.parent)
    args = parser.parse_args()
    root = args.root
    source = root/"upstream-ultrastarfox2/SF2"
    static = json.loads((root/"assets/localization/starfox2-static.json").read_text(encoding="utf-8"))
    english, japanese = script(source/"MSG/ENGLISH.INC"), script(source/"MSG/JAPANESE.INC")
    alternative = script(source/"MSG/AEONGEN.INC")
    if any((a["speaker"], a["kind"]) != (b["speaker"], b["kind"]) for a,b in zip(english, japanese)):
        raise ValueError("SF2 source language speaker/control metadata differ")
    with (root/"assets/localization/starfox2-translations.tsv").open(encoding="utf-8", newline="") as file:
        translated = list(csv.DictReader(file, delimiter="\t"))
    if [int(row["id"]) for row in translated] != list(range(1,217)):
        raise ValueError("Missing/reordered SF2 translation IDs")
    for row in translated:
        if int(row["id"]) != 84 and any(not row[language].strip() for language in ("de","fr","es")):
            raise ValueError(f"Missing SF2 translation: {row['id']}")
    review_path = root/"assets/localization/starfox2-review.json"
    review = json.loads(review_path.read_text(encoding="utf-8")) if review_path.exists() else {}
    review_current = bool(review.get("reviewed_input_sha256")) and all(
        hashlib.sha256((root/path).read_bytes()).hexdigest() == digest
        for path,digest in review.get("reviewed_input_sha256",{}).items())
    translation_status = "authored_translation_agent_reviewed" if review_current else "authored_translation_draft"
    catalog = {"schema":1,"source_commit":"02499a4710ce009f27b180dc7da52c2e09556196",
        "languages":{"en":"upstream","ja":"upstream","de":translation_status,
                     "fr":translation_status,"es":translation_status,"en-GB":"shares_en"},
        "translation_review":{"status":"agent_review_completed" if review_current else "review_pending_or_stale",
            "record":"assets/localization/starfox2-review.json",
            "independent_fluent_speaker_acceptance":"pending"},
        "messages":[]}
    for index, (en, ja, alternate, row) in enumerate(zip(english,japanese,alternative,translated),1):
        catalog["messages"].append({"id":index,"speaker":en["speaker"],"kind":en["kind"],
            "en":plain(en["tokens"]),"ja_source":plain(ja["tokens"]),
            "ja":static["japanese_menu_records"].get(str(index),plain(ja["tokens"])),
            "en_alternate":plain(alternate["tokens"]),
            **{language:row[language] for language in ("de","fr","es")}})
    (root/"assets/localization/starfox2-dialogue.json").write_text(json.dumps(catalog,ensure_ascii=False,indent=2)+"\n",encoding="utf-8")
    original_font = (source/"FONT/MME.BIN").read_bytes()
    source_map = mapping(source/"MSG/chrmapen.dat")
    glyphs = parse_bdf((root/"assets/fonts/misaki_gothic.bdf").read_text())
    title_fonts = {}
    languages = {"ja":((source/"FONT/MMJ.BIN").read_bytes(),
        [encode(unicodedata.normalize("NFD",static["japanese_menu_records"][str(index)]).replace("\u3099","\uff9e").replace("\u309a","\uff9f")
                if str(index) in static["japanese_menu_records"] else row["tokens"],
                mapping(source/"MSG/chrmapjp.dat")) for index,row in enumerate(japanese,1)])}
    for language in ("de","fr","es"):
        texts = [row[language] for row in translated]
        font, table = native_latin_font(original_font, source_map, texts, glyphs, compact=True)
        title_fonts[language], title_map = native_latin_font(original_font, source_map, texts, glyphs)
        if table != title_map:
            raise ValueError("Title and dialogue native character maps differ")
        if ((len(font)+15)//16)*16+len(title_fonts[language]) > len(original_font):
            raise ValueError("Localized title/dialogue fonts exceed the original native font slot")
        # Native button icons retain source encoding; ordinary words use the
        # same ASCII codes plus a per-language accented-letter mapping.
        encode_map = {code:token for code,token in table.items() if not token.startswith("[")}
        for key,value in {"(Y)":bytes([0x3d]),"(X)":bytes([0x29]),"(B)":bytes([0x28]),
            "(L)":bytes([0x2b]),"(R)":bytes([0x2a]),
            "(START)":bytes([0x40,0x11,0x23,0x11,0x24]),
            "(SELECT)":bytes([0x5d,0x11,0x5e,0x11,0x26])}.items():
            for text_index,text in enumerate(texts):
                if key in text:
                    # Temporary private-use sentinels are replaced after
                    # normal text encoding, never sent to the source font.
                    texts[text_index] = text.replace(key,"".join(chr(0xe000+byte) for byte in value))
        encoded = []
        for index,text in enumerate(texts):
            if index == 107:
                encoded.append(bytes([0x7c]))
                continue
            output = bytearray()
            for piece in re.split(r"([\ue000-\ue0ff])",text):
                if len(piece)==1 and 0xe000 <= ord(piece) <= 0xe0ff:
                    output.append(ord(piece)-0xe000)
                else:
                    output.extend(encode(piece,encode_map))
            encoded.append(bytes(output))
        languages[language] = font, encoded
    source_rom = (root/"upstream-ultrastarfox2/SF2.SFC").read_bytes()
    lines = ["// Generated by tools/import_starfox2_localization.py. Do not edit.",
        "// Latin glyphs derive from Misaki Gothic, Copyright (C) 2002-2021 Num Kadoma.",
        "// License: assets/fonts/README.md. Native Japanese/button glyphs: pinned SF2 source.","#pragma once",
        "#include <array>","#include <cstdint>","#include <span>","#include <string_view>",
        "namespace starfox::localization::sf2 {",
        "inline constexpr unsigned message_count = 216;",
        f"inline constexpr std::uint32_t source_rom_crc = 0x{__import__('zlib').crc32(source_rom):08x}U;",
        f"inline constexpr unsigned original_font_size = {len(original_font)};",
        f"inline constexpr std::uint32_t original_font_crc = 0x{__import__('zlib').crc32(original_font):08x}U;"]
    for language,(font,records) in languages.items():
        lines.append(f"inline constexpr unsigned char font_{language}[] = {literal(font)};")
        title_font = title_fonts.get(language,b"")
        lines.append(f"inline constexpr unsigned char title_font_{language}[] = {literal(title_font)};")
        lines.append(f"inline constexpr std::array<std::string_view,message_count> messages_{language}{{{{")
        lines += [f"    std::string_view{{{literal(record)},{len(record)}}}," for record in records]
        lines.append("}};")
        print(f"{language}: {len(records)} native messages, {sum(map(len,records))} text bytes, {len(font)} font bytes")
    lines += ["struct StaticText { std::string_view symbol,source; std::array<std::string_view,3> values; };",
              "inline constexpr StaticText static_text[] = {"]
    def view(value: bytes) -> str:
        return f"std::string_view{{{literal(value)},{len(value)}}}"
    for row in static["literal_records"]:
        if row["symbol"].endswith("MSG"):
            for language in ("de","fr","es"):
                if any(len(line.strip())>9 or re.search(r"[^A-Z0-9 ]",line) for line in row[language]):
                    raise ValueError(f"3D end-card line exceeds the source nine-letter alphabet footprint: {row['symbol']}/{language}")
        payloads = {key:b"".join(value.encode("ascii")+b"\0" for value in row[key])
                    for key in ("source","de","fr","es")}
        if any(len(payloads[key])>len(payloads["source"]) for key in ("de","fr","es")):
            raise ValueError(f"Static text exceeds source slot: {row['symbol']}")
        lines.append('    {"'+row["symbol"]+'",'+view(payloads["source"])+',{{'+
            ','.join(view(payloads[language]) for language in ("de","fr","es"))+'}}},')
    lines += ["};","struct CreditText { std::string_view source; std::array<std::string_view,3> values; };",
              "inline constexpr CreditText credit_text[] = {"]
    for row in static["credits"]:
        lines.append('    {'+view(row["source"].encode("ascii"))+',{{'+
            ','.join(view(row[language].encode("ascii")) for language in ("de","fr","es"))+'}}},')
    lines.append("};")
    lines += ["} // namespace starfox::localization::sf2",""]
    (root/"include/starfox/localization/starfox2_native.hpp").write_text("\n".join(lines),encoding="ascii",newline="\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
