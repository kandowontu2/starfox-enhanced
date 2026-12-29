"""Conservative source/profile-seeded 65816 CFG inventory, NOT a closure proof.

Reads raw LoROM, symbols, source and profiles; never changes those inputs.
Instruction lengths come exclusively from inventory_65816_metadata.cpp's JSON
export of the pinned core. Build/run that helper separately before using this
tool. No compiler, emulator, downloads or asset copies are launched here.

Example:
  python tools/inventory_65816.py --game sf1 --rom PATH_TO_RAW_ROM \
    --metadata build/validation/active/inventory_65816_metadata.json \
    --symbols assets/symbols/ultrastarfox.txt --source-root upstream-ultrastarfox/SF \
    --profile build/validation/active/block1.tsv --seed DO_STRAT_L:20

--seed accepts SYMBOL[:MX] or hexadecimal ADDRESS[:MX]. Unknown entry widths
split into the four native modes. Profiles use translate_65816.py's five-column
format. --relocation SRC:DST:SIZE adds a hexadecimal ROM-to-runtime mapping,
including an observed heap relocation. Unresolved indirect transfers, unknown
return widths and mutable bytes remain explicit. Source labels attached to
instructions are roots; labels attached to data are reported separately.

--candidates PATH writes missing guarded candidates in the translator's exact
five-column format, and PATH.json preserves game/ROM identity, source/observed
root evidence, relocation origin and every unresolved edge. Candidate trust
stops at unknown call returns, PLP and XCE. Source width declarations remain
source evidence, not proof that a path executes. The broad inventory is kept
separate from this more selective export.
"""
import argparse
from collections import Counter, defaultdict, deque
import hashlib
import json
from pathlib import Path
import re

WIDTHS = (0, 0x10, 0x20, 0x30)
CONDITIONAL = {0x10, 0x30, 0x50, 0x70, 0x90, 0xb0, 0xd0, 0xf0}
INDIRECT = {0x6c, 0x7c, 0xdc, 0xfc}
RETURNS = {0x40, 0x60, 0x6b}
DATA = {"db", "dw", "dl", "dd", "ds", "dsb", "dsw", "dcb", "dcb.b", "dcb.w", "incbin", "equ", "="}
RUNTIME_MODES = {"a8", "a16", "i8", "i16", "ai8", "ai16", "a8i16", "a16i8"}
NAME = r"[A-Za-z_][A-Za-z_0-9.]*"
MODE_MASKS = {"a8": (0x20, 0), "a16": (0, 0x20), "i8": (0x10, 0),
              "i16": (0, 0x10), "ai8": (0x30, 0), "ai16": (0, 0x30),
              "a8i16": (0x20, 0x10), "a16i8": (0x10, 0x20)}


def stack_effect(opcode, width):
    """Byte effects from the pinned OpPush/OpPop and PEA/PEI/PER classes.

    Native A and XY widths are independent. None is an unknown byte; integer
    tokens represent PHP's saved M/X bits. Return frames are handled separately.
    """
    a, xy = (1 if width & 0x20 else 2), (1 if width & 0x10 else 2)
    pushes = {0x08: 1, 0x48: a, 0xda: xy, 0x5a: xy, 0x0b: 2,
              0x8b: 1, 0x4b: 1, 0xf4: 2, 0xd4: 2, 0x62: 2}
    pops = {0x28: 1, 0x68: a, 0xfa: xy, 0x7a: xy, 0x2b: 2, 0xab: 1}
    return pushes.get(opcode, 0), pops.get(opcode, 0)


def writes_memory(entry):
    _, mnemonic, form = entry
    return mnemonic in {"STA", "STX", "STY", "STZ", "TRB", "TSB", "MVN", "MVP"} or (
        mnemonic in {"ASL", "LSR", "ROL", "ROR", "INC", "DEC"} and form != "A")


def decode(image, meta, pc, width):
    opcode = image.byte(pc)
    length = meta[width][opcode][0]
    raw = [image.byte((pc & 0xff0000) | ((pc + i) & 65535)) for i in range(length)]
    following = (pc & 0xff0000) | ((pc + length) & 65535)
    operand = sum(value << (8 * i) for i, value in enumerate(raw[1:]))
    return opcode, operand, following


def branch_target(pc, following, opcode, operand):
    bits = 16 if opcode == 0x82 else 8
    offset = operand - (1 << bits) if operand & (1 << (bits - 1)) else operand
    return (pc & 0xff0000) | ((following + offset) & 65535)


class ReturnSummaries:
    """Prove return widths only when every explored returning path is safe.

    No SP/DBR/direct-page value assumptions: any ordinary memory write could
    alias the return frame or saved P, so it rejects the entire call summary.
    TXS/TCS, unknown PLP, indirect transfers, interrupts and recursion also
    reject. General A/X/Y writes are safe until used to write SP. Bounds limit
    analysis, never turn a partial traversal into a successful summary.
    """
    def __init__(self, image, meta, limit=256):
        self.image, self.meta, self.limit = image, meta, limit
        self.cache, self.active, self.failures = {}, set(), Counter()

    def get(self, pc, width, return_opcode):
        key = pc, width, return_opcode
        if key in self.cache:
            return self.cache[key]
        if key in self.active or len(self.active) >= 16:
            return None, "recursive_or_deep_call"
        self.active.add(key)
        try:
            result = self.walk(pc, width, return_opcode)
        finally:
            self.active.remove(key)
        self.cache[key] = result
        if result[0] is None:
            self.failures[result[1]] += 1
        return result

    def walk(self, entry, initial_width, return_opcode):
        pending, seen, results = deque([(entry, initial_width, ())]), set(), set()
        while pending:
            pc, width, stack = pending.popleft()
            state = pc, width, stack
            if state in seen:
                continue
            if len(seen) >= self.limit or len(stack) > 64:
                return None, "summary_state_or_stack_limit"
            seen.add(state)
            try:
                opcode, operand, following = decode(self.image, self.meta, pc, width)
            except ValueError:
                return None, "unmapped_summary_code"
            if opcode in RETURNS:
                if opcode != return_opcode or stack:
                    return None, "unbalanced_or_wrong_return_frame"
                results.add(width)
                continue
            if opcode in INDIRECT or opcode in {0x00, 0x02, 0xcb, 0xdb, 0xfb, 0x1b, 0x9a}:
                return None, "uncertain_control_or_stack_register"
            if writes_memory(self.meta[width][opcode]):
                return None, "memory_write_may_alias_frame"
            if opcode in {0x20, 0x22}:
                target = operand if opcode == 0x22 else (pc & 0xff0000) | operand
                outputs, reason = self.get(target, width, 0x6b if opcode == 0x22 else 0x60)
                if outputs is None:
                    return None, "callee:" + reason.removeprefix("callee:")
                pending.extend((following, out, stack) for out in outputs)
                continue
            if opcode in {0x4c, 0x5c}:
                pending.append((operand if opcode == 0x5c else (pc & 0xff0000) | operand, width, stack))
                continue
            if opcode in CONDITIONAL | {0x80, 0x82}:
                pending.append((branch_target(pc, following, opcode, operand), width, stack))
                if opcode in CONDITIONAL:
                    pending.append((following, width, stack))
                continue
            pushed, popped = stack_effect(opcode, width)
            if popped:
                if len(stack) < popped:
                    return None, "pull_crosses_return_frame"
                if opcode == 0x28:
                    if stack[-1] is None:
                        return None, "PLP_from_unknown_byte"
                    width = stack[-1]
                stack = stack[:-popped]
            if pushed:
                stack += (width,) if opcode == 0x08 else (None,) * pushed
            if opcode == 0xc2:
                width &= ~(operand & 0x30)
            elif opcode == 0xe2:
                width |= operand & 0x30
            pending.append((following, width, stack))
        return (tuple(sorted(results)), "balanced_native_stack") if results else (None, "no_proven_return")


def number(value):
    return int(value.removeprefix("$").removeprefix("0x"), 16)


def symbols(path):
    result = defaultdict(list)
    for line in path.read_text(errors="replace").splitlines():
        match = re.fullmatch(r"\s*(\S+)\s+\$([0-9a-fA-F]+)\s*", line)
        if match:
            address = int(match[2], 16)
            if address <= 0xffffff:
                result[match[1].upper()].append(address)
    return result


def metadata(path):
    data = json.loads(path.read_text())
    if data.get("schema") != 1:
        raise ValueError("unsupported metadata schema; use the pinned metadata exporter")
    result = {number(key): value for key, value in data["modes"].items()}
    if set(result) != set(WIDTHS):
        raise ValueError("metadata must contain all four native M/X modes")
    for entries in result.values():
        if len(entries) != 256 or any(len(row) != 3 or not 1 <= row[0] <= 4 for row in entries):
            raise ValueError("invalid exported opcode metadata")
    return result


def source_inventory(roots, names, opnames):
    code, data, callbacks, relocations = [], [], [], []
    seen = set()
    for root in roots:
        for path in sorted(root.rglob("*")):
            if path.suffix.lower() not in {".asm", ".inc"} or not path.is_file():
                continue
            resolved = path.resolve()
            if resolved in seen:
                continue
            seen.add(resolved)
            pending, widths, conditionals, constant_conditions = [], set(WIDTHS), [], []
            macro_depth, scope = 0, ""
            for line_no, original in enumerate(path.read_text(errors="replace").splitlines(), 1):
                text = original.split(";", 1)[0].rstrip()
                if not text.strip():
                    continue
                location = {"file": str(path), "line": line_no}
                directive = text.strip().lower()
                first = directive.split(None, 1)[0]
                if re.search(r"\bmacro\b", directive) and not macro_depth:
                    macro_depth = 1
                    pending.clear()
                    continue
                if macro_depth:
                    if first in {"endm", "endmacro"}:
                        macro_depth -= 1
                    continue
                if re.fullmatch(r"if(?:eq|ne|gt|lt|ge|le|d|nd|c|nc)", first):
                    conditionals.append(set(widths))
                    literal = re.fullmatch(r"if(eq|ne)\s+([01])", directive)
                    constant_conditions.append((literal[2] == "0") == (literal[1] == "eq") if literal else None)
                    pending.clear()
                    continue
                if first in {"elseif", "else"} and conditionals:
                    if constant_conditions[-1] is not None:
                        constant_conditions[-1] = not constant_conditions[-1] if first == "else" else None
                    widths |= conditionals[-1]
                    pending.clear()
                    continue
                if first in {"endc", "endif"} and conditionals:
                    constant_conditions.pop()
                    widths |= conditionals.pop()
                    pending.clear()
                    continue
                # These assembly directives constrain encoding, but are not
                # runtime instructions. Keep their hints separate from data.
                mask = {"shorta": (0x20, True), "longa": (0x20, False),
                        "shorti": (0x10, True), "longi": (0x10, False)}.get(directive)
                if mask:
                    bit, enabled = mask
                    widths = {(w | bit) if enabled else (w & ~bit) for w in widths}
                    continue
                cb = re.search(r"\b(s_set_(?:strat|collstrat|endcollstrat|expstrat))\s+([^;]+)", text, re.I)
                if cb:
                    args = cb[2].split(",")
                    if len(args) >= 2:
                        target = args[1].strip().lstrip("#")
                        target = re.sub(r"&WM$", "", target, flags=re.I)
                        qualified = scope + target if target.startswith(".") else target
                        addresses = names.get(qualified.upper(), []) if re.fullmatch(NAME, qualified) else []
                        callbacks.append({**location, "macro": cb[1], "target": target,
                                          "qualified": qualified, "addresses": addresses,
                                          "inactive": False in constant_conditions,
                                          "conditional": bool(conditionals), "resolved": bool(addresses)})
                if re.search(r"\borg\b|\b(?:_mvn|sasm_mvn)\b", text, re.I):
                    relocations.append({**location, "source": text.strip()})
                # A column-zero name can be a label or an equate. Macro
                # definitions and declarations are not executable roots.
                label = re.match(r"^(" + NAME + r")(?::)?(?:\s+(.*))?$", text)
                if label:
                    tail = (label[2] or "").strip()
                    token = tail.split(None, 1)[0].lower() if tail else ""
                    if token in {"macro", "equ", "="}:
                        pending.clear()
                        continue
                    pending.append({**location, "name": label[1], "widths": sorted(widths),
                                    "inactive": False in constant_conditions,
                                    "conditional": bool(conditionals),
                                    "addresses": names.get(label[1].upper(), [])})
                    scope = label[1]
                    text = tail
                    if not text:
                        continue
                token = text.strip().split(None, 1)[0].lower()
                mnemonic = token.split(".", 1)[0]
                if mnemonic in opnames or token in RUNTIME_MODES:
                    for item in pending:
                        item["first_operation"] = mnemonic
                    code.extend(pending)
                elif token in DATA or mnemonic in DATA:
                    data.extend(pending)
                # Unknown macro expansions are deliberately not classified.
                pending.clear()
                if token in MODE_MASKS:
                    set_bits, clear_bits = MODE_MASKS[token]
                    widths = {(width | set_bits) & ~clear_bits for width in widths}
                elif mnemonic in {"rep", "sep"}:
                    immediate = re.search(r"#\$([0-9a-f]+)\b", text, re.I)
                    if immediate:
                        bits = int(immediate[1], 16) & 0x30
                        widths = {width | bits if mnemonic == "sep" else width & ~bits for width in widths}
    return code, data, callbacks, relocations


def generated(path):
    result = set()
    for row in re.finditer(r"SF_(?:STEP|END)\((0x[0-9a-f]+),([^;]+)\);", path.read_text(), re.I):
        values = [int(value.strip(), 16) for value in row[2].split(",")]
        pc, opcode, width = int(row[1], 16), values[0], values[1]
        result.add((pc, width, opcode))
        result.update((pc, key >> 8, key & 255) for key in values[2:])
    return result


def default_relocations(game, names):
    def first(name):
        return names.get(name, [None])[0]
    result = []
    if game in {"sf1", "ex"}:
        if first("XROUTINES") is not None and first("XOFFSET"):
            result.append((0x028000, first("XROUTINES"), first("XOFFSET"), "BANK2/RAMSTUFF"))
        if first("NMIHAN") is not None and first("NMIHANEND") is not None:
            result.append((first("NMIHAN"), 0x000101, first("NMIHANEND") - first("NMIHAN"), "NMI handler"))
    else:
        end = first("XREND")
        if end and first("XROUTINES") is not None:
            result.append((0x028000, first("XROUTINES"), end - 0x028000, "RAMSTUFF"))
        if first("RAMPATHSTART") and first("RAMPATHEND") and first("RAMPATHAREA"):
            result.append((first("RAMPATHSTART"), first("RAMPATHAREA"),
                           first("RAMPATHEND") - first("RAMPATHSTART"), "PATHKERN actual code extent"))
        if first("IRQHAN") and first("IRQHANEND"):
            result.append((first("IRQHAN"), 0x00010c, first("IRQHANEND") - first("IRQHAN"), "IRQ handler"))
    return result


class Image:
    def __init__(self, path, relocations):
        self.data = path.read_bytes()
        self.header = 512 if len(self.data) % 32768 == 512 else 0
        self.relocations = relocations

    def origin(self, address):
        for index, (source, target, size, _) in enumerate(self.relocations):
            if target <= address < target + size:
                return source + address - target, index
        bank, low = address >> 16, address & 65535
        # Mirror low WRAM code without changing its execution PBR.
        if bank in {0x7e, 0x7f} or ((bank & 0x7f) < 0x40 and low < 0x2000):
            if bank != 0x7f and low < 0x2000:
                for alias in (low, 0x7e0000 | low):
                    for index, (source, target, size, _) in enumerate(self.relocations):
                        if target <= alias < target + size:
                            return source + alias - target, index
            raise ValueError("no static relocation for WRAM code")
        return address, None

    def byte(self, address):
        return self.rom(self.origin(address)[0])

    def rom(self, address):
        bank, low = address >> 16, address & 65535
        if bank in {0x7e, 0x7f} or low < 0x8000:
            raise ValueError("not a mapped raw LoROM code address")
        offset = self.header + (bank & 0x7f) * 32768 + (low & 32767)
        if offset >= len(self.data):
            raise ValueError("address exceeds raw LoROM")
        return self.data[offset]


def sf2_strategy_callback_roots(image, names, meta, callbacks):
    """Resolve bounded missing local labels from emitted strategy stores.

    No guessed modes: propagate every native input width through the actual
    Do_strat_l bytes up to JMP [tjmp], rejecting unknown mode-changing calls.
    """
    # Bounds/order come from the concrete source routines, not a whole-bank
    # opcode scan. Particle strat0/strat1 are the two source-ordered setters.
    configs = [
        ("MAKEBUBBLE_SROU_L", "strat2", 0x300, "x", 0, 1),
        ("MAKESPLASHPOOL_SROU_L", "strat2", 0x300, "x", 0, 1),
        ("GOTODEMOPLAYER_ISTRAT", "wait_nextmap_start", 0xdd, "x", 0, 1),
        ("PLAYER_ISTRAT", "waitdemoend", 0x90, "x", 0, 1),
        ("COPY_SPLAYER_SHIELD_L", "strat", 0xab, "y", 0, 1),
        ("COPY_PLAYER_SHIELD_L", "strat", 0x70, "y", 0, 1),
        ("CRASH_FLASH", "strat", 0x80, "x", 0, 1),
        ("EXPLODE_STRAT", "here", 0xa0, "x", 0, 1),
        ("PLAYER_PARTICLE_ISTRAT", "strat0", 0x50, "x", 0, 2),
        ("PLAYER_PARTICLE_ISTRAT", "strat1", 0x50, "x", 1, 2),
    ]
    targets = {parent + "." + local.upper() for parent, local, *_ in configs}
    if not targets & {cb["qualified"].upper() for cb in callbacks}:
        return []
    start, tjmp = names["DO_STRAT_L"][0], names["TJMP"][0]
    dispatch = bytes(image.byte(start + i) for i in range(0x180))
    needle = bytes((0xdc, tjmp & 255, tjmp >> 8))
    positions = [i for i in range(len(dispatch) - 2) if dispatch[i:i + 3] == needle]
    if len(positions) != 1:
        raise ValueError("SF2 strategy dispatcher transfer is not unique")
    transfer, widths, pending, seen = start + positions[0], set(), deque((start, w) for w in WIDTHS), set()
    while pending:
        pc, width = pending.popleft()
        if (pc, width) in seen or not start <= pc <= transfer:
            continue
        seen.add((pc, width))
        if pc == transfer:
            widths.add(width)
            continue
        opcode, operand, following = decode(image, meta, pc, width)
        if opcode in {0x00, 0x02, 0x28, 0xcb, 0xdb, 0xfb, 0x20, 0x22, 0xfc}:
            raise ValueError("Unknown mode change before SF2 strategy callback")
        if opcode == 0xc2:
            width &= ~(operand & 0x30)
        elif opcode == 0xe2:
            width |= operand & 0x30
        if opcode in RETURNS:
            continue
        if opcode in CONDITIONAL | {0x80, 0x82}:
            pending.append((branch_target(pc, following, opcode, operand), width))
            if opcode not in {0x80, 0x82}:
                pending.append((following, width))
        elif opcode in {0x4c, 0x5c}:
            pending.append((operand if opcode == 0x5c else (pc & 0xff0000) | operand, width))
        elif opcode in INDIRECT:
            raise ValueError("Unknown transfer before SF2 strategy callback")
        else:
            pending.append((following, width))
    if widths != {0x20}:
        raise ValueError("SF2 strategy dispatcher does not prove a8/i16")
    roots = []
    for parent, local, bound, register, ordinal, expected in configs:
        item = next((cb for cb in callbacks if cb["qualified"].upper() == parent + "." + local.upper()), None)
        if item is None:
            continue
        if item.get("inactive"):
            continue
        source_line = Path(item["file"]).read_text(errors="replace").splitlines()[item["line"] - 1]
        if not re.search(r"\bs_set_strat\s+" + register + r"\s*,\s*\." + local + r"\b", source_line, re.I):
            raise ValueError("Strategy callback source/register contract changed")
        base = names[parent][0]
        data = bytes(image.byte(base + i) for i in range(bound))
        matches = []
        length, bank = (13, 10) if register == "x" else (15, 11)
        middle = bytes.fromhex("95 19 e2 20 a9" if register == "x" else "99 19 00 e2 20 a9")
        final = bytes.fromhex("95 1b" if register == "x" else "99 1b 00")
        for i in range(len(data) - length + 1):
            raw = data[i:i + length]
            target = raw[3] | raw[4] << 8 | raw[bank] << 16
            if (raw[:3] == bytes.fromhex("c2 20 a9") and raw[5:bank] == middle
                    and raw[bank + 1:] == final and base <= target < base + bound):
                matches.append((base + i, target, raw.hex(" ")))
        if len(matches) != expected or names["AL_STRATPTR"] != [0x19]:
            raise ValueError("SF2 emitted local strategy store is ambiguous: " + item["qualified"])
        store, target, signature = matches[ordinal]
        item.update(addresses=[target], resolved=True, emitted_store=f"{store:06x}", entry_mx="20")
        roots.append((target, {**item, "setter_pc": f"{store:06x}", "setter_bytes": signature,
            "setter_register": register, "parent_bound": f"{bound:x}", "source_order": ordinal,
            "dispatcher": "Do_strat_l", "dispatcher_pc": f"{start:06x}", "transfer_pc": f"{transfer:06x}",
            "width_basis": "all four input widths reach emitted JMP [tjmp] with M/X=20",
            "source_contract": "RAMSROU.ASM:3057-3131; STRATMAC.INC:2300-2310"}))
    return roots


def inventory(args):
    for root in args.source_root:
        if not root.is_dir():
            raise ValueError("source root is not a directory: " + str(root))
    names, meta = symbols(args.symbols), metadata(args.metadata)
    maps = default_relocations(args.game, names)
    for value in args.relocation:
        fields = value.split(":")
        if len(fields) != 3:
            raise ValueError("relocation must be SRC:DST:SIZE in hexadecimal")
        source, target, size = map(number, fields)
        if size <= 0 or target + size > 0x1000000:
            raise ValueError("invalid relocation extent")
        maps.insert(0, (source, target, size, "explicit"))
    image, compiled = Image(args.rom, maps), generated(args.generated)
    summaries = ReturnSummaries(image, meta)
    call_proofs, plp_proofs = {}, set()
    opnames = {entry[1].lower() for entries in meta.values() for entry in entries} | {"jsl", "jml"}
    source_code, source_data, callbacks, source_maps = source_inventory(args.source_root, names, opnames)
    emitted_roots = sf2_strategy_callback_roots(image, names, meta, callbacks) if args.game == "sf2" else []
    queue, reasons, nodes, issues = deque(), defaultdict(set), {}, set()
    profile_keys, profile_mismatches = set(), set()
    trusted_roots, trusted_details, trusted_edges, predicted = {}, {}, defaultdict(set), {}
    origin = None
    source_checks = Counter()
    data_addresses = {address for item in source_data if not item.get("inactive") for address in item["addresses"]}

    def enqueue(pc, widths, reason, trusted=False, carry_trust=True, details=None):
        if not 0 <= pc <= 0xffffff:
            issues.add((pc, -1, "out_of_range_target", reason))
            return
        for width in widths:
            if width not in WIDTHS:
                raise ValueError("M/X mask must be 00, 10, 20 or 30")
            key = pc, width
            if trusted and (key not in trusted_roots or reason == "profile"):
                trusted_roots[key] = reason
                trusted_details[key] = details or {}
            if origin is not None and carry_trust:
                trusted_edges[origin].add(key)
            if not reasons[key]:
                queue.append(key)
            reasons[key].add(reason)

    for seed in args.seed:
        fields = seed.rsplit(":", 1)
        widths = [number(fields[1])] if len(fields) == 2 else WIDTHS
        label = fields[0]
        addresses = names.get(label.upper())
        if addresses is None:
            try:
                addresses = [number(label)]
            except ValueError as error:
                raise ValueError("unknown seed symbol: " + label) from error
        for address in addresses:
            enqueue(address, widths, "explicit:" + label, trusted=len(fields) == 2, details={"seed": seed})
    for item in source_code:
        if item.get("inactive"):
            continue
        for address in item["addresses"]:
            confirmed = False
            try:
                operation = {"jsl": "jsr", "jml": "jmp"}.get(item["first_operation"], item["first_operation"])
                actual = meta[item["widths"][0]][image.byte(address)][1].lower()
                confirmed = operation == actual
                source_checks["matching_first_mnemonic" if confirmed else "first_mnemonic_mismatch"] += 1
            except ValueError:
                source_checks["unmapped_label"] += 1
            trusted = confirmed and len(item["widths"]) == 1 and len(item["addresses"]) == 1 and not item["conditional"]
            enqueue(address, item["widths"], "source:" + item["name"], trusted=trusted,
                    details={"file": item["file"], "line": item["line"],
                             "first_operation": item["first_operation"], "width_basis": "source assembly declarations"})
    for item in callbacks:
        if item.get("inactive"):
            continue
        for address in item["addresses"]:
            enqueue(address, WIDTHS, "callback:" + item["target"])
    for address, evidence in emitted_roots:
        enqueue(address, [0x20], "emitted_callback:" + evidence["qualified"], trusted=True, details=evidence)
    for path in args.profile:
        for line_no, line in enumerate(path.read_text().splitlines(), 1):
            if not line.strip():
                continue
            fields = line.split()
            if len(fields) != 5:
                raise ValueError(f"{path}:{line_no}: expected five-column translation profile")
            pc, width, opcode, _dest = map(number, fields[:4])
            if not 0 <= opcode <= 255:
                raise ValueError("invalid profile opcode")
            profile_keys.add((pc, width, opcode))
            enqueue(pc, [width], "profile", trusted=True, details={"file": str(path), "line": line_no})
            try:
                if image.byte(pc) != opcode:
                    profile_mismatches.add((pc, width, opcode))
                    issues.add((pc, width, "mutable_profile_opcode",
                                f"profile opcode ${opcode:02x} differs from static source bytes"))
            except ValueError:
                pass
    # Native interrupt vectors provide independent roots beyond play traces.
    for vector in (0xffe4, 0xffe6, 0xffe8, 0xffea, 0xffee):
        try:
            target = image.byte(vector) | image.byte(vector + 1) << 8
            if target not in (0, 0xffff):
                enqueue(target, WIDTHS, f"native_vector:{vector:04x}")
        except ValueError:
            pass

    def issue(pc, width, kind, detail=""):
        issues.add((pc, width, kind, detail))

    terminators = Counter()
    while queue and len(nodes) < args.max_nodes:
        pc, width = queue.popleft()
        origin = pc, width
        try:
            opcode = image.byte(pc)
            length, mnemonic, _format = meta[width][opcode]
            # The pinned core fetches operands through PBR with 16-bit wrap.
            raw = [image.byte((pc & 0xff0000) | ((pc + i) & 65535)) for i in range(length)]
        except ValueError as error:
            issue(pc, width, "unmapped_code", str(error))
            continue
        nodes[pc, width] = opcode, mnemonic
        next_pc = (pc & 0xff0000) | ((pc + length) & 65535)
        predicted[origin] = next_pc
        operand = sum(value << (8 * i) for i, value in enumerate(raw[1:]))
        if opcode in RETURNS:
            predicted[origin] = pc
            terminators[mnemonic] += 1
            if opcode == 0x40:
                issue(pc, width, "rti_target_and_status", "runtime interrupt frame")
            continue
        if opcode in INDIRECT:
            predicted[origin] = pc
            issue(pc, width, "indirect_call" if opcode == 0xfc else "indirect_jump",
                  f"{mnemonic} operand ${operand:04x}; needs source table/abstract register resolution")
            if opcode == 0xfc:
                enqueue(next_pc, WIDTHS, "unknown_call_return_width", carry_trust=False)
            continue
        if opcode in {0x00, 0x02, 0xdb}:
            predicted[origin] = pc
            issue(pc, width, "software_interrupt_or_stop", mnemonic)
            continue
        if opcode in {0x20, 0x22}:
            target = operand if opcode == 0x22 else (pc & 0xff0000) | operand
            predicted[origin] = target
            enqueue(target, [width], "direct_call")
            outputs, reason = summaries.get(target, width, 0x6b if opcode == 0x22 else 0x60)
            if outputs is None:
                issue(pc, width, "unknown_call_return_width", f"callee ${target:06x}: {reason}")
                enqueue(next_pc, WIDTHS, "unknown_call_return_width", carry_trust=False)
            else:
                call_proofs[origin] = target, outputs
                enqueue(next_pc, outputs, "balanced_call_summary")
            continue
        if opcode in {0x4c, 0x5c}:
            predicted[origin] = operand if opcode == 0x5c else (pc & 0xff0000) | operand
            enqueue(operand if opcode == 0x5c else (pc & 0xff0000) | operand, [width], "direct_jump")
            continue
        if opcode in CONDITIONAL | {0x80, 0x82}:
            bits = 16 if opcode == 0x82 else 8
            displacement = operand - (1 << bits) if operand & (1 << (bits - 1)) else operand
            target = (pc & 0xff0000) | ((next_pc + displacement) & 65535)
            if opcode not in CONDITIONAL:
                predicted[origin] = target
            enqueue(target, [width], "branch")
            if opcode in CONDITIONAL:
                enqueue(next_pc, [width], "branch_fallthrough")
            continue
        if opcode == 0xc2:
            enqueue(next_pc, [width & ~(operand & 0x30)], "REP")
        elif opcode == 0xe2:
            enqueue(next_pc, [width | (operand & 0x30)], "SEP")
        elif opcode in {0x28, 0xfb}:
            issue(pc, width, "unknown_status" if opcode == 0x28 else "native_emulation_transition", mnemonic)
            enqueue(next_pc, WIDTHS, "unknown_status", carry_trust=False)
        elif opcode in {0x1b, 0x9a}:
            issue(pc, width, "unknown_stack_pointer", mnemonic)
            enqueue(next_pc, [width], "unknown_stack_pointer", carry_trust=False)
        else:
            enqueue(next_pc, [width], "fallthrough")

    # Context-sensitive status stack: a PHP marker can cross a proven balanced
    # call, but never an uncertain write, SP change, unknown pull or callee.
    profile_pairs = {(pc, width) for pc, width, _ in profile_keys}
    mismatch_pairs = {(pc, width) for pc, width, _ in profile_mismatches}
    trusted, trusted_methods, frontier = {}, defaultdict(set), deque()
    seen_contexts = set()
    for key, reason in trusted_roots.items():
        frontier.append((key, (), key, reason, frozenset()))
    while frontier and len(seen_contexts) < args.max_nodes * 2:
        key, stack, root, reason, methods = frontier.popleft()
        if key not in nodes or key in mismatch_pairs or (key, stack) in seen_contexts or len(stack) > 64:
            continue
        seen_contexts.add((key, stack))
        if key[0] in data_addresses and key not in profile_pairs and not reason.startswith("explicit:"):
            continue
        trusted.setdefault(key, (root, reason))
        trusted_methods[key].update(methods)
        pc, width = key
        opcode, operand, following = decode(image, meta, pc, width)
        if opcode in RETURNS or opcode in INDIRECT or opcode in {0x00, 0x02, 0xdb, 0xfb, 0x1b, 0x9a}:
            continue
        if opcode in {0x20, 0x22}:
            target = operand if opcode == 0x22 else (pc & 0xff0000) | operand
            frontier.append(((target, width), (), root, reason, methods))
            proof = call_proofs.get(key)
            if proof:
                for output in proof[1]:
                    frontier.append(((following, output), stack, root, reason, methods | {"balanced_call_summary"}))
            continue
        pushed, popped = stack_effect(opcode, width)
        if opcode == 0x28:
            if not stack or stack[-1] is None:
                continue
            restored = stack[-1]
            plp_proofs.add((pc, width, restored))
            frontier.append(((following, restored), stack[:-1], root, reason, methods | {"balanced_PHP_PLP"}))
            continue
        if popped:
            stack = stack[:-popped] if len(stack) >= popped else ()
        if pushed:
            stack += (width,) if opcode == 0x08 else (None,) * pushed
        if writes_memory(meta[width][opcode]):
            stack = (None,) * len(stack)
        for dest in sorted(trusted_edges[key]):
            frontier.append((dest, stack, root, reason, methods))
    missing = [(pc, width, opcode, mnemonic) for (pc, width), (opcode, mnemonic) in nodes.items()
               if (pc, width, opcode) not in compiled]
    candidates = [(pc, width, opcode, mnemonic) for pc, width, opcode, mnemonic in missing if (pc, width) in trusted]
    cap = args.max_report
    def bounded(items):
        return list(items)[:cap]
    dynamic = []
    if args.game == "sf2":
        dynamic.append({"source": "SF2/ASM/RAMMISMA.ASM; copied by MISMAP.ASM mm_heapcopy",
                        "start": names.get("HEAP_RUNMARIOSTART_L", []),
                        "end": names.get("HEAP_RUNMARIOEND_L", []),
                        "runtime_base": "heap + mmx_ramprogaddr; use --relocation for a concrete instance"})
    report = {
        "status": "incomplete conservative inventory; source labels/hints and unknown widths can over-approximate data",
        "game": args.game, "rom_size": len(image.data), "copier_header": image.header,
        "metadata_sha256": hashlib.sha256(args.metadata.read_bytes()).hexdigest(),
        "generated_sha256": hashlib.sha256(args.generated.read_bytes()).hexdigest(),
        "counts": {"decoded_pc_width_pairs": len(nodes), "unique_pcs": len({pc for pc, _ in nodes}),
                   "generated_covered_pairs": len(nodes) - len(missing), "generated_missing_pairs": len(missing),
                   "profile_variants": len(profile_keys), "profile_generated_missing": len(profile_keys - compiled),
                   "mutable_profile_variants": len(profile_mismatches), "queued_at_limit": len(queue),
                   "source_code_labels": len(source_code), "source_data_labels": len(source_data),
                   "trusted_decoded_pairs": len(trusted), "trusted_generated_missing": len(candidates),
                   "proven_call_sites": len(call_proofs), "proven_PLP_transitions": len(plp_proofs),
                   "trusted_stack_contexts": len(seen_contexts), "trusted_contexts_at_limit": len(frontier),
                   "conservative_only_missing": len(missing) - len(candidates),
                   "source_callbacks": len(callbacks),
                   "unresolved_source_callbacks": sum(not item["resolved"] and not item.get("inactive") for item in callbacks),
                   "inactive_source_callbacks": sum(bool(item.get("inactive")) for item in callbacks),
                   "emitted_callback_roots": len(emitted_roots),
                   "unresolved_edges": len(issues)},
        "limitations": ["Native modes only; XCE/emulation transitions require separate analysis.",
                        "Call summaries require balanced native stacks and reject ordinary memory writes that may alias frames.",
                        "No indirect target, concrete memory-alias or runtime relocation solver yet.",
                        "Unknown source macros, inactive conditional assembly and source/code address aliases need review.",
                        "Mutable instructions/operands and dynamic heap relocation require concrete template instances.",
                        "No complete-closure claim; lists are capped by --max-report."],
        "terminators": dict(terminators),
        "source_validation": dict(source_checks),
        "call_summary_rejections": dict(summaries.failures),
        "trusted_unresolved_by_kind": dict(Counter(kind for pc, width, kind, _ in issues if (pc, width) in trusted)),
        "trusted_missing_roots": [{"evidence": reason, "count": count}
            for reason, count in Counter(trusted[pc, width][1] for pc, width, _, _ in candidates).most_common(30)],
        "trusted_generated_missing": bounded({"pc": f"{pc:06x}", "mx": f"{width:02x}",
                "opcode": f"{opcode:02x}", "mnemonic": mnemonic,
                "root": f"{trusted[pc, width][0][0]:06x}:{trusted[pc, width][0][1]:02x}",
                "evidence": trusted[pc, width][1]}
                for pc, width, opcode, mnemonic in sorted(candidates)),
        "unresolved_by_kind": dict(Counter(item[2] for item in issues)),
        "unresolved": bounded({"pc": f"{pc:06x}", "mx": f"{width:02x}", "kind": kind, "detail": detail}
                              for pc, width, kind, detail in sorted(issues)),
        "generated_missing": bounded({"pc": f"{pc:06x}", "mx": f"{width:02x}", "opcode": f"{opcode:02x}",
                                       "mnemonic": mnemonic} for pc, width, opcode, mnemonic in sorted(missing)),
        "profile_generated_missing": bounded([f"{pc:06x}", f"{width:02x}", f"{opcode:02x}"]
                                             for pc, width, opcode in sorted(profile_keys - compiled)),
        "source_code_examples": bounded(source_code), "source_data_examples": bounded(source_data),
        "source_callbacks": bounded(callbacks), "source_relocation_statements": bounded(source_maps),
        "emitted_callback_evidence": [evidence for _, evidence in emitted_roots],
        "separate_execution_classes": {
            "host_probe": {"symbol": "Check_ConectCont", "note": "Session owns physical controller/region probes; not a campaign callback"},
            "manual_native": {"entries": ["03e3f5", "7f744b", "7f7e75", "7f7e87", "7f7e9c", "7f7eac"],
                              "note": "Guarded fast paths; not an unconditional PC/MX closure exemption"}} if args.game == "sf2" else {},
        "static_relocations": [{"source": f"{s:06x}", "target": f"{t:06x}", "size": f"{n:x}", "reason": reason}
                               for s, t, n, reason in maps], "dynamic_templates": dynamic,
    }
    if args.candidates:
        roots, root_ids, rows = [], {}, []
        for pc, width, opcode, _ in sorted(candidates):
            root, reason = trusted[pc, width]
            if args.candidate_root_prefix and not reason.startswith(args.candidate_root_prefix):
                continue
            root_key = (*root, reason)
            if root_key not in root_ids:
                root_ids[root_key] = len(roots)
                roots.append({"pc": f"{root[0]:06x}", "mx": f"{root[1]:02x}", "evidence": reason,
                              **trusted_details.get(root, {})})
            source_pc, relocation = image.origin(pc)
            rows.append([f"{pc:06x}", f"{width:02x}", f"{opcode:02x}",
                         f"{predicted[pc, width]:06x}", 1, root_ids[root_key], relocation, f"{source_pc:06x}",
                         sorted(trusted_methods[pc, width])])
        sidecar = {"schema": 1, "game": args.game,
                   "status": "guarded static candidates, not proven runtime reachability or complete closure",
                   "rom_sha256": hashlib.sha256(image.data[image.header:]).hexdigest(),
                   "metadata_sha256": report["metadata_sha256"],
                   "generated_sha256": report["generated_sha256"],
                   "trust_policy": "Observed or source-declared roots; context-sensitive PHP/PLP tokens and proven balanced call summaries; uncertain memory writes invalidate saved status; unknown returns/SP changes block trust.",
                   "fields": ["pc", "mx", "opcode", "next", "weight", "root", "relocation", "source_rom_pc", "stack_proofs"],
                   "roots": roots, "relocations": report["static_relocations"], "rows": rows,
                   "unresolved_by_kind": report["unresolved_by_kind"],
                   "unresolved_fields": ["pc", "mx", "kind", "detail", "trusted_frontier"],
                   "unresolved": [[f"{pc:06x}", f"{width:02x}", kind, detail, (pc, width) in trusted]
                                  for pc, width, kind, detail in sorted(issues)],
                   "call_summary_fields": ["call_pc", "input_mx", "callee_pc", "return_mx"],
                   "call_summaries": [[f"{pc:06x}", f"{width:02x}", f"{target:06x}", [f"{out:02x}" for out in outputs]]
                                      for (pc, width), (target, outputs) in sorted(call_proofs.items())],
                   "PLP_proof_fields": ["pc", "input_mx", "restored_mx"],
                   "PLP_proofs": [[f"{pc:06x}", f"{width:02x}", f"{out:02x}"] for pc, width, out in sorted(plp_proofs)]}
        args.candidates.write_text("".join(" ".join(map(str, row[:5])) + "\n" for row in rows))
        sidecar_path = args.candidates.with_suffix(args.candidates.suffix + ".json")
        sidecar_path.write_text(json.dumps(sidecar, separators=(",", ":")) + "\n")
        report["candidate_output"] = {"profile": str(args.candidates), "provenance": str(sidecar_path), "rows": len(rows)}
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--game", choices=("sf1", "ex", "sf2"), required=True)
    parser.add_argument("--rom", type=Path, required=True)
    parser.add_argument("--metadata", type=Path, required=True)
    parser.add_argument("--symbols", type=Path, required=True)
    parser.add_argument("--source-root", type=Path, action="append", default=[])
    parser.add_argument("--profile", type=Path, action="append", default=[])
    parser.add_argument("--seed", action="append", default=[])
    parser.add_argument("--relocation", action="append", default=[])
    parser.add_argument("--generated", type=Path, default=Path("src/simulation/translated_blocks.inl"))
    parser.add_argument("--max-nodes", type=int, default=300000)
    parser.add_argument("--max-report", type=int, default=300)
    parser.add_argument("--output", type=Path, help="optional JSON receipt; otherwise stdout")
    parser.add_argument("--candidates", type=Path, help="missing trusted five-column translator TSV plus .json provenance")
    parser.add_argument("--candidate-root-prefix", help="export only candidates rooted in this evidence prefix")
    args = parser.parse_args()
    if args.max_nodes < 1 or args.max_report < 1:
        parser.error("limits must be positive")
    try:
        validation = Path(__file__).resolve().parents[1] / "build" / "validation"
        inputs = {args.rom.resolve(), args.symbols.resolve(), args.metadata.resolve(), args.generated.resolve(),
                  *(path.resolve() for path in args.profile)}
        outputs = [path for path in (args.output, args.candidates) if path]
        if args.candidates:
            outputs.append(args.candidates.with_suffix(args.candidates.suffix + ".json"))
        resolved_outputs = [path.resolve() for path in outputs]
        if len(set(resolved_outputs)) != len(resolved_outputs):
            raise ValueError("output paths must be distinct")
        for path in resolved_outputs:
            if not path.is_relative_to(validation.resolve()) or path in inputs:
                raise ValueError("outputs must stay under build/validation and must not overwrite an input")
        report = json.dumps(inventory(args), indent=2) + "\n"
        if args.output:
            args.output.write_text(report)
        else:
            print(report, end="")
    except (OSError, ValueError, KeyError) as error:
        parser.exit(2, f"inventory: {error}\n")


if __name__ == "__main__":
    main()
