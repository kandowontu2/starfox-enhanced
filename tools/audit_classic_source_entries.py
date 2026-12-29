"""Source-anchored SF1/EX CPU entry audit, not emitted-code closure proof.

Reads sparse EX source directly from local Git blobs without materializing it.
Reports metadata only: no source bodies, ROM operands, or runtime code output.
"""
import argparse
from collections import Counter
import hashlib
import json
from pathlib import Path, PurePosixPath
import re
import subprocess

import inventory_65816 as inventory


class SourceReader:
    def __init__(self):
        self.hashes, self.references = {}, Counter()

    def record(self, name, raw):
        self.hashes[name] = hashlib.sha256(raw).hexdigest()
        text = raw.decode("utf-8", errors="replace")
        for line in text.splitlines():
            self.references.update(target.upper() for target in re.findall(
                r"\b(?:jsr|jsl|jmp|jml)\s+([A-Za-z_][A-Za-z_0-9]*)", line.split(";", 1)[0], re.I))
        return text


class SourceFile:
    def __init__(self, name, read):
        self.name, self.read = name, read
        self.suffix = PurePosixPath(name).suffix

    def __str__(self): return self.name
    def __lt__(self, other): return self.name < other.name
    def resolve(self): return self.name
    def is_file(self): return True
    def read_text(self, **kwargs): return self.read()


class SourceRoot:
    def __init__(self, files): self.files = files
    def rglob(self, pattern): return self.files


class GitSources(SourceReader):
    def __init__(self, repo):
        super().__init__()
        self.repo = repo
        self.commit = subprocess.check_output(["git", "-C", str(repo), "rev-parse", "HEAD"]).decode().strip()
        self.process = subprocess.Popen(["git", "-C", str(repo), "cat-file", "--batch"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)

    def read(self, path):
        self.process.stdin.write((self.commit + ":" + path + "\n").encode())
        self.process.stdin.flush()
        header = self.process.stdout.readline().split()
        if len(header) != 3 or header[1] != b"blob": raise ValueError("Expected local source blob: " + path)
        size = int(header[2])
        if size > 8 * 1024 * 1024: raise ValueError("Source blob exceeds audit bound")
        raw = self.process.stdout.read(size)
        if len(raw) != size or self.process.stdout.read(1) != b"\n": raise ValueError("Truncated Git source blob")
        return self.record(f"{self.repo}@{self.commit}:{path}", raw)

    def root(self):
        paths = subprocess.check_output(["git", "-C", str(self.repo), "ls-tree", "-r", "--name-only",
            self.commit, "SFES"]).decode().splitlines()
        return SourceRoot([SourceFile(f"{self.repo}@{self.commit}:{p}", lambda p=p: self.read(p))
            for p in paths if PurePosixPath(p).suffix.lower() in {".asm", ".inc"}])

    def close(self):
        self.process.stdin.close()
        self.process.wait(timeout=5)
        self.process.stdout.close()
        self.process.stderr.close()


def audit(game, root, reader, symbols, compiled, opnames):
    names = inventory.symbols(symbols)
    code, data, callbacks, relocations = inventory.source_inventory([root], names, opnames)
    pcs = {pc for pc, width, opcode in compiled}
    variants = {}
    for pc, width, opcode in compiled:
        variants.setdefault(pc, set()).add(width)
    entries = []
    for item in code:
        if item["inactive"] or item["conditional"] or len(item["addresses"]) != 1: continue
        pc = item["addresses"][0]
        entries.append({"symbol": item["name"], "pc": f"{pc:06x}", "file": item["file"],
            "line": item["line"], "first_operation": item["first_operation"],
            "source_declared_mx": [f"{w:02x}" for w in item["widths"]],
            "generated_mx": [f"{w:02x}" for w in sorted(variants.get(pc, ()))],
            "generated_pc_present": pc in pcs,
            "textual_direct_references": reader.references[item["name"].upper()]})
    entries.sort(key=lambda row: (row["generated_pc_present"], -row["textual_direct_references"], row["symbol"]))
    return {"game": game, "symbol_sha256": hashlib.sha256(symbols.read_bytes()).hexdigest(),
        "counts": {"source_code_labels": len(code), "source_data_labels": len(data),
            "unconditional_single_address_entries": len(entries),
            "entries_without_generated_pc": sum(not row["generated_pc_present"] for row in entries),
            "source_callbacks": len(callbacks), "unresolved_callbacks": sum(not row["resolved"] for row in callbacks)},
        "entries": entries, "source_file_sha256": reader.hashes,
        "default_relocations": [{"source": f"{s:06x}", "target": f"{t:06x}", "size": f"{n:x}", "reason": why}
            for s, t, n, why in inventory.default_relocations(game, names)]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    validation = Path("build/validation").resolve()
    if not args.output.resolve().is_relative_to(validation): parser.error("Output must stay in build/validation")
    generated = Path("src/simulation/translated_blocks.inl")
    compiled = inventory.generated(generated)
    meta = inventory.metadata(Path("build/validation/active/inventory-metadata.json"))
    opnames = {entry[1].lower() for table in meta.values() for entry in table} | {"jml", "jsl"}
    sf1 = SourceReader()
    files = [SourceFile(str(p), lambda p=p: sf1.record(str(p), p.read_bytes()))
        for p in Path("upstream-ultrastarfox/SF").rglob("*") if p.is_file() and p.suffix.lower() in {".asm", ".inc"}]
    results = [audit("sf1", SourceRoot(files), sf1, Path("assets/symbols/ultrastarfox.txt"), compiled, opnames)]
    ex = GitSources(Path("upstream-star-fox-ex"))
    try: results.append(audit("ex", ex.root(), ex, Path("assets/symbols/starfox-ex.txt"), compiled, opnames))
    finally: ex.close()
    result = {"schema": 1, "status": "source-entry audit only; not runtime reachability or emitted-code closure",
        "generated_sha256": hashlib.sha256(generated.read_bytes()).hexdigest(), "generated_variants": len(compiled),
        "limitations": ["Source macros and conditional branches are not assembler expansion proof.",
            "Entry M/X declarations are encoding hints, not runtime mode proof.",
            "Generated-PC absence does not account for manual native handlers.",
            "No EX ROM bytes were available to validate opcode or instruction spans.",
            "Textual direct references may occur inside inactive branches or macro definitions.",
            "This CPU audit does not inventory GSU code or permit native runtime promotion."], "games": results}
    args.output.write_text(json.dumps(result, separators=(",", ":")) + "\n")
    print(json.dumps({"output": str(args.output), "bytes": args.output.stat().st_size,
        "games": [{"game": game["game"], **game["counts"]} for game in results]}))


if __name__ == "__main__": main()
