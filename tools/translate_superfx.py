"""Generate guarded native GSU blocks without discarding opcode/successor variants."""
import argparse
from collections import Counter, defaultdict
from dataclasses import dataclass
import hashlib
import json
from pathlib import Path
import re
import sys


@dataclass
class NativeNode:
    opcodes: list
    variants: list
    primary: tuple


def read_profiles(paths):
    counts = defaultdict(Counter)
    for path in paths:
        with path.open(encoding="ascii") as source:
            for number, row in enumerate(source, 1):
                if not row.strip() or row.lstrip().startswith("#"):
                    continue
                try:
                    pc, op, dest, count = row.split()
                    pc, op, dest = (int(value, 16) for value in (pc, op, dest))
                    count = int(count)
                    if not (0 <= pc <= 0xffffffff and 0 <= op <= 255
                            and 0 <= dest <= 0xffffffff and count >= 0):
                        raise ValueError("out-of-range trace value")
                except ValueError as error:
                    raise ValueError(f"{path}:{number}: invalid GSU profile row") from error
                if pc < (1 << 24):  # Exclude the host bootstrap sentinel.
                    counts[pc][op, dest] += count
    return counts


def profile_nodes(counts):
    result = {}
    for pc, values in counts.items():
        # Explicit tie ordering makes new PCs independent of input file order.
        variants = sorted(values, key=lambda variant: (-values[variant], variant))
        opcodes = list(dict.fromkeys(op for op, _ in variants))
        result[pc] = NativeNode(opcodes, variants, variants[0])
    return result


_CASE = re.compile(r"^\s*case\s+0x([0-9a-fA-F]+)\s*:\s*$")
_STEP = re.compile(r"\bnative_step\s*<([^>]+)>\s*\(\s*\)")
_GUARD = re.compile(r"\bpipeline_address\s*!=\s*0x([0-9a-fA-F]+)\b")
_SUCCESSORS = re.compile(r"^\s*// native-successors primary=(\S+) variants=(\S+)\s*$")


def _variant(text):
    op, dest = text.split(":")
    op = int(op, 0)
    dest = None if dest == "?" else int(dest, 0)
    if not (0 <= op <= 255 and (dest is None or 0 <= dest <= 0xffffffff)):
        raise ValueError("out-of-range generated successor")
    return op, dest


def parse_generated(text):
    """Read legacy one-op cases and lossless successor metadata.

    A legacy return does not reveal its predicted successor. Preserve that
    uncertainty (and its return) instead of guessing from adjacent addresses.
    """
    blocks = []
    for row in text.splitlines():
        match = _CASE.fullmatch(row)
        if match:
            pc = int(match[1], 16)
            if pc >= 1 << 24:
                raise ValueError("generated PC exceeds cartridge address space")
            blocks.append((pc, []))
        elif blocks:
            blocks[-1][1].append(row)
        elif row.strip() and not row.lstrip().startswith("//"):
            raise ValueError("unexpected text before generated cases")
    result = {}
    for index, (pc, lines) in enumerate(blocks):
        body = "\n".join(lines)
        steps = _STEP.findall(body)
        guards = _GUARD.findall(body)
        if len(steps) != 1 or len(guards) != 1 or int(guards[0], 16) != pc:
            raise ValueError(f"case 0x{pc:06x}: expected one matching guarded native step")
        opcodes = [int(value.strip(), 0) for value in steps[0].split(",")]
        if not opcodes or any(not 0 <= op <= 255 for op in opcodes) or len(set(opcodes)) != len(opcodes):
            raise ValueError(f"case 0x{pc:06x}: invalid opcode alternatives")
        falls_through = "[[fallthrough]]" in body
        successor = blocks[index + 1][0] if index + 1 < len(blocks) else None
        if falls_through and successor is None:
            raise ValueError(f"case 0x{pc:06x}: final case cannot fall through")
        metadata = [match for row in lines if (match := _SUCCESSORS.fullmatch(row))]
        if any("native-successors" in row and not _SUCCESSORS.fullmatch(row) for row in lines):
            raise ValueError(f"case 0x{pc:06x}: malformed successor metadata")
        if metadata:
            if len(metadata) != 1:
                raise ValueError(f"case 0x{pc:06x}: duplicate successor metadata")
            primary = _variant(metadata[0][1])
            variants = [_variant(value) for value in metadata[0][2].split(",")]
            if (primary[0] != opcodes[0] or primary not in variants
                    or len(set(variants)) != len(variants)
                    or set(op for op, _ in variants) != set(opcodes)
                    or (falls_through and primary[1] != successor)):
                raise ValueError(f"case 0x{pc:06x}: inconsistent successor metadata")
        else:
            primary = opcodes[0], successor if falls_through else None
            variants = [(op, primary[1] if op == primary[0] else None) for op in opcodes]
        if pc in result:
            raise ValueError(f"duplicate generated case 0x{pc:06x}")
        result[pc] = NativeNode(opcodes, variants, primary)
    return result


def merge_nodes(target, incoming):
    """Keep the first input's primary/order; append the complete variant union."""
    for pc, node in incoming.items():
        if pc not in target:
            target[pc] = NativeNode(list(node.opcodes), list(node.variants), node.primary)
            continue
        existing = target[pc]
        existing.opcodes.extend(op for op in node.opcodes if op not in existing.opcodes)
        existing.variants.extend(variant for variant in node.variants if variant not in existing.variants)
    return target


def _format_variant(variant):
    op, dest = variant
    return f"0x{op:02x}:" + ("?" if dest is None else f"0x{dest:06x}")


def render(nodes):
    ordered = sorted(nodes)
    yield "// Generated by tools/translate_superfx.py. Operands and ALT flags remain live."
    for index, pc in enumerate(ordered):
        node = nodes[pc]
        dest = node.primary[1]
        more = (dest is not None and index + 1 < len(ordered)
                and dest == ordered[index + 1] and 0 < dest - pc <= 3)
        yield f"case 0x{pc:06x}:"
        yield ("    // native-successors primary=" + _format_variant(node.primary)
               + " variants=" + ",".join(map(_format_variant, node.variants)))
        opcodes = ",".join(f"0x{op:02x}" for op in node.opcodes)
        yield f"    if(count>=budget || pipeline_address!=0x{pc:06x} || !native_step<{opcodes}>()) return count;"
        yield "    ++count;"
        yield "    [[fallthrough]];" if more else "    return count;"


def load_nodes(paths, merge_generated=()):
    base = {}
    for path in merge_generated:
        merge_nodes(base, parse_generated(path.read_text(encoding="ascii")))
    nodes = merge_nodes({}, base)
    merge_nodes(nodes, profile_nodes(read_profiles(paths)))
    return base, nodes


def generate(paths, merge_generated=()):
    _, nodes = load_nodes(paths, merge_generated)
    yield from render(nodes)


def _keys(nodes):
    return {
        "pcs": set(nodes),
        "opcode_variants": {(pc, op) for pc, node in nodes.items() for op in node.opcodes},
        "successor_variants": {(pc, op, dest) for pc, node in nodes.items()
                               for op, dest in node.variants if dest is not None},
        "unknown_successors": {(pc, op) for pc, node in nodes.items()
                               for op, dest in node.variants if dest is None},
    }


def receipt(base, nodes, output):
    before, after = _keys(base), _keys(nodes)
    return {
        "schema": 1,
        "base": {key: len(values) for key, values in before.items()},
        "result": {key: len(values) for key, values in after.items()},
        "added": {key: len(after[key] - before[key]) for key in before},
        "removed": {key: len(before[key] - after[key]) for key in before},
        "preserved_primary_successors": sum(nodes[pc].primary == node.primary for pc, node in base.items()),
        "sha256": hashlib.sha256(output.encode("ascii")).hexdigest(),
    }


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("profiles", nargs="*", type=Path)
    parser.add_argument("-o", type=Path, default=Path("src/simulation/superfx_native_blocks.inl"))
    parser.add_argument("--merge-generated", action="append", type=Path, default=[], metavar="PATH",
                        help="retain every existing guarded case, opcode and successor; repeatable")
    parser.add_argument("--receipt", type=Path, help="write compact merge counts and output SHA-256 as JSON")
    args = parser.parse_args(argv)
    if not args.profiles and not args.merge_generated:
        parser.error("provide a profile or --merge-generated input")
    base, nodes = load_nodes(args.profiles, args.merge_generated)
    output = "\n".join(render(nodes)) + "\n"
    result = receipt(base, nodes, output)
    with args.o.open("w", encoding="ascii", newline="\n") as destination:
        destination.write(output)
    if args.receipt:
        with args.receipt.open("w", encoding="ascii", newline="\n") as destination:
            destination.write(json.dumps(result, sort_keys=True, indent=2) + "\n")
    print(f"GSU native merge: {result['result']} sha256={result['sha256']}", file=sys.stderr)
    return result


if __name__ == "__main__":
    main()
