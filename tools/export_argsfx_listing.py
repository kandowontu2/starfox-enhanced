"""Parse the probed ARGSFXX listing format without inventing source locations.

No-argument NOP-only and fixed REP/SEP bodies are proved semantically. Raw DB
wrappers require explicit name/definition-hash/architecture/opcode approval.
Encoding declarations never establish runtime CPU mode.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re

CPU = set("adc and asl bcc bcs beq bit bmi bne bpl bra brk brl bvc bvs clc cld cli clv cmp cop cpx cpy dec dex dey eor inc inx iny jml jmp jsl jsr lda ldx ldy lsr mvn mvp nop ora pea pei per pha phb phd phk php phx phy pla plb pld plp plx ply rep rol ror rti rtl rts sbc sec sed sei sep sta stp stx sty stz tax tay tcd tcs tdc trb tsb tsc tsx txa txs txy tya tyx wai wdm xba xce".split())
GSU = set("stop nop cache lsr rol bra blt bge bne beq bpl bmi bcc bcs bvc bvs to move with stw stb loop alt1 alt2 alt3 ldw ldb plot rpix swap color colour cmode not add adc sub sbc cmp merge and bic mult umult sbk link sex asr div2 ror jmp ljmp lob fmult lmult ibt lms sms from moves hib or xor inc getc ramb romb dec getb getbh getbl getbs iwt lm sm".split())


def number(text):
    text = text.strip()
    if re.fullmatch(r"\$[0-9a-f]+", text, re.I):return int(text[1:], 16)
    if re.fullmatch(r"0x[0-9a-f]+", text, re.I):return int(text, 16)
    if re.fullmatch(r"[0-9]+", text):return int(text)
    if re.fullmatch(r"[01]+b", text, re.I):return int(text[:-1], 2)
    raise ValueError("non-numeric expression")


def macro_definition_hash(name, body):
    """Hash lower-case, uncommented, whitespace-normalized definition text."""
    normalized = [re.sub(r"\s+", " ", line.strip().lower()) for line in body]
    return hashlib.sha256((name.lower() + " macro\n" + "\n".join(normalized) + "\nendm\n").encode("ascii")).hexdigest()


def gsu_size(opcode):
    return 3 if opcode >= 0xf0 else 2 if 0xa0 <= opcode <= 0xaf or 5 <= opcode <= 15 else 1


def macro_plans(sources, approved_db_macros=()):
    plans, definitions, constants = {}, {}, {}
    for source in sources:
        name, body, arguments = None, [], False
        for line in source.splitlines():
            text = re.sub(r"\s+", " ", line.split(";", 1)[0].strip().lower())
            match = re.fullmatch(r"(\w+)\s+macro(?:\s+(.*))?", text)
            if match:name, body, arguments = match[1], [], bool(match[2]);continue
            if name and text == "endm":
                definition = None if arguments else tuple(body)
                if name in definitions and definitions[name] != definition:definition = None
                definitions[name] = definition
                name, body = None, [];continue
            if name and text:body.append(text)
            elif not name:
                equate = re.fullmatch(r"(\w+)\s+(?:equ\s+|=\s*)(\S+)", text)
                if equate:
                    try:value = number(equate[2])
                    except ValueError:continue
                    key = equate[1]
                    constants[key] = value if key not in constants or constants[key] == value else None
    approvals = {}
    for item in approved_db_macros:
        approvals.setdefault(item["name"].lower(), []).append(item)
    for name, body in definitions.items():
        plans[name] = None
        if body is None:continue
        semantic = [s for s in body if s != "list on"]
        if semantic and len(semantic) <= 256 and all(s == "nop" for s in semantic):
            plans[name] = ("nop", len(semantic));continue
        instructions = [s for s in semantic if s not in {"shorta", "longa", "shorti", "longi"}]
        if instructions and all(re.fullmatch(r"(?:rep|sep)\s+#\S+", s) for s in instructions):
            chunks = []
            try:
                for instruction in instructions:
                    mnemonic, expression = instruction.split(" #", 1)
                    terms = expression.split("+")
                    mask = sum(constants[t] if t in constants else number(t) for t in terms)
                    if not 0 <= mask <= 255:raise ValueError()
                    chunks.append(bytes((0xc2 if mnemonic == "rep" else 0xe2, mask)))
            except (ValueError, TypeError):continue
            plans[name] = ("65816", chunks);continue
        if len(semantic) == 1 and re.fullmatch(r"db\s+[^,]+", semantic[0]):
            try:opcode = number(semantic[0].split(None, 1)[1])
            except ValueError:continue
            digest = macro_definition_hash(name, body)
            for approval in approvals.get(name, ()):
                if (approval.get("definition_sha256") == digest and approval.get("architecture") == "gsu"
                        and approval.get("opcode") == opcode and 0 <= opcode <= 255 and gsu_size(opcode) == 1):
                    plans[name] = ("gsu", [bytes((opcode,))]);break
    return plans


class MacroDefinitionState:
    """Suppress definitions, including ARGSFXX's adjacent duplicate declaration echo."""
    def __init__(self):
        self.stack = []
        self.previous = None
        self.duplicate_echoes = 0
        self.unsupported_nested = 0

    def consume(self, address, encoded, text):
        lower = text.lower()
        declaration = (address, lower) if not encoded and re.fullmatch(r"\w+\s+macro(?:\s+.*)?", lower) else None
        previous, self.previous = self.previous, declaration
        if declaration is not None:
            if self.stack and declaration == previous and declaration == self.stack[-1]:
                self.duplicate_echoes += 1
            else:
                if self.stack:self.unsupported_nested += 1
                self.stack.append(declaration)
            return True
        if self.stack:
            if lower == "endm":self.stack.pop()
            return True
        return False


def export_listing(listing, sources, approved_db_macros=()):
    plans = macro_plans(sources, approved_db_macros)
    result = {"instructions": [], "data_ranges": [], "gaps": [], "source_location_available": False}
    architecture, origin, cursor = "65816", None, None
    definitions = MacroDefinitionState()

    def gap(reason, address, **details):
        result["gaps"].append({"architecture": architecture, "address": address, "reason": reason, **details})

    def emit(address, chunks, evidence):
        nonlocal cursor
        if origin is None:
            gap("instruction_without_numeric_org", address);cursor = None;return
        if cursor is not None and cursor != address:gap("unexplained_pc_advance", address, previous=cursor)
        for chunk in chunks:
            physical = origin[1] + address - origin[0]
            if physical < 0 or address > 0xffffff or (address & 65535) + len(chunk) > 65536:
                gap("unsupported_address_span", address);cursor = None;return
            result["instructions"].append({"architecture": architecture, "logical_address": address,
                "physical_address": physical, "opcode": chunk[0], "length": len(chunk),
                "source_location": None, "evidence": evidence,
                "encoded_span_sha256": hashlib.sha256(chunk).hexdigest()})
            address += len(chunk)
        cursor = address

    for line in listing.replace("\r", "").split("\n"):
        match = re.match(r"^\s*([0-9A-Fa-f]{8})\t([0-9A-Fa-f]*)\t+(.*)$", line)
        if not match:continue
        address, encoded, text = int(match[1], 16), match[2], match[3].split(";", 1)[0].strip()
        lower = text.lower()
        if definitions.consume(address, encoded, text):continue
        if not lower:continue
        word = lower.split(None, 1)[0]
        if word == "org":
            try:
                logical, physical = map(number, text.split(None, 1)[1].split(","))
                if logical != address or not 0 <= logical <= 0xffffff or not 0 <= physical <= 0xffffffff:raise ValueError()
                origin, cursor = (logical, physical), logical
            except (ValueError, IndexError):gap("unsupported_org", address);origin, cursor = None, None
            continue
        if lower in {"mario on", "mario off"}:
            architecture = "gsu" if lower.endswith("on") else "65816";continue
        if word == "db":
            try:
                values = [number(v) for v in text.split(None, 1)[1].split(",")]
                if not values or any(v > 255 for v in values):raise ValueError()
                start = address - len(values)  # DB displays its POST-emission PC.
                if cursor is not None and start != cursor:gap("data_span_start_mismatch", start, previous=cursor)
                result["data_ranges"].append({"architecture": architecture, "logical_start": start,
                    "logical_end": address, "physical_start": origin[1] + start - origin[0] if origin else None})
                cursor = address
            except (ValueError, IndexError):gap("unsupported_data", address);cursor = None
            continue
        if word in plans:
            plan = plans[word]
            if lower != word or plan is None or (plan[0] != "nop" and plan[0] != architecture) or cursor != address:
                gap("unsupported_macro", address, macro=word);cursor = None
            else:
                chunks = [bytes((0xea if architecture == "65816" else 1,))] * plan[1] if plan[0] == "nop" else plan[1]
                emit(address, chunks, "verified_macro:" + word)
            continue
        if encoded:
            if word.split(".", 1)[0] not in (CPU if architecture == "65816" else GSU):
                gap("unsupported_encoded_row", address);cursor = None;continue
            try:
                raw = bytes.fromhex(encoded);chunks = []
                if architecture == "65816":
                    if not 1 <= len(raw) <= 4:raise ValueError()
                    chunks = [raw]
                else:
                    at = 0
                    while at < len(raw):
                        op = raw[at];size = gsu_size(op)
                        if at + size > len(raw):raise ValueError()
                        chunks.append(raw[at:at + size]);at += size
                emit(address, chunks, "listing_direct")
            except ValueError:gap("invalid_encoded_instruction", address);cursor = None
        elif origin and word not in {"longa", "shorta", "longi", "shorti", "list"}:
            gap("unsupported_unencoded_row", address, operation=word);cursor = None
        elif lower == "list off":gap("listing_disabled", address)
    if definitions.stack:gap("unterminated_macro_definition", None)
    if definitions.unsupported_nested:gap("unsupported_nested_macro_definition", None)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--listing", type=Path, required=True)
    parser.add_argument("--source", type=Path, action="append", required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--approved-db-macros", type=Path, help="JSON array of explicitly approved name/hash/architecture/opcode records")
    args = parser.parse_args()
    validation = Path(__file__).resolve().parents[1] / "build" / "validation"
    inputs = [args.listing, *args.source, *([args.approved_db_macros] if args.approved_db_macros else [])]
    if not args.output.resolve().is_relative_to(validation.resolve()) or args.output.resolve() in {p.resolve() for p in inputs}:
        parser.error("output must stay under build/validation, distinct from inputs")
    approvals = json.loads(args.approved_db_macros.read_text()) if args.approved_db_macros else []
    result = export_listing(args.listing.read_text(encoding="ascii"), [p.read_text(encoding="ascii") for p in args.source], approvals)
    result["inputs"] = [{"path": str(p), "sha256": hashlib.sha256(p.read_bytes()).hexdigest()} for p in inputs]
    args.output.write_text(json.dumps(result, indent=2) + "\n")
    print(f"instructions={len(result['instructions'])} data_ranges={len(result['data_ranges'])} gaps={len(result['gaps'])}")


if __name__ == "__main__":main()
