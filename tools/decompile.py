#!/usr/bin/env python3
"""Build a browsable, local decompilation beside a RedShell native build."""

import argparse
import bisect
import csv
import os
from pathlib import Path
import re
import subprocess

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "build"
FUNCTION = re.compile(rb"^void (fn|orig)_([0-9A-F]{8})\(")


def native_functions(generated, out):
    """Prefer the original body over the host trampoline for HLE imports."""
    locations = {}
    for shard in sorted(generated.glob("shard_*.cpp")):
        path = os.path.relpath(shard, out)
        with shard.open("rb") as source:
            for line, text in enumerate(source, 1):
                if match := FUNCTION.match(text):
                    kind, address = (field.decode() for field in match.groups())
                    if kind == "orig" or address not in locations:
                        locations[address] = path, line, kind
    return locations


def read_rows(path):
    with path.open(encoding="utf-8") as data:
        return list(csv.DictReader(data, delimiter="\t"))


def package(out, generated):
    functions = read_rows(out / "functions.tsv")
    log = (out / "decompiler.log").read_text(errors="replace")
    marker = f"Export complete: {len(functions)} decompiled, 0 failed"
    if not functions or marker not in log or (out / "failures.tsv").stat().st_size:
        raise RuntimeError(f"Incomplete decompilation, see {out / 'decompiler.log'}")

    native = native_functions(generated, out)
    if {row["address"] for row in functions} != native.keys() or len(functions) != len(native):
        raise RuntimeError("Function addresses differ from the native build. Lift again.")
    patches = sorted((int(p["address"], 16), int(p["bytes"])) for p in read_rows(out / "patches.tsv"))
    # A patch may span two functions or change a single byte inside an instruction.
    starts = [int(f["address"], 16) for f in functions]
    changed = set()
    for start, size in patches:
        i = max(0, bisect.bisect_right(starts, start) - 1)
        while i < len(starts) and starts[i] < start + size:
            if start < int(functions[i]["end"], 16):
                changed.add(starts[i])
            i += 1

    hooks = []
    diagnostics = 0
    fields = ["address", "end", "module", "name", "instructions", "patched", "warnings",
              "indirect_jumps", "source", "native_cpp", "line", "symbol"]
    with (out / "index.tsv").open("x", encoding="utf-8", newline="") as index:
        writer = csv.DictWriter(index, fields, delimiter="\t", lineterminator="\n")
        writer.writeheader()
        for row in functions:
            address, name, module = row["address"], row["name"], row["module"]
            code = (out / "raw" / f"{address}.c").read_text(encoding="utf-8").strip()
            if not code or "{" not in code or "}" not in code:
                raise RuntimeError(f"Missing function body at {address}")
            path, line, kind = native[address]
            source = Path("src") / module / address[:4] / f"{address}_{name[:110]}.c"
            (out / source.parent).mkdir(parents=True, exist_ok=True)
            symbol = f"{kind}_{address}"
            with (out / source).open("x", encoding="utf-8") as body:
                body.write(f"// {module} 0x{address}  {name}\n")
                body.write(f"// Native C++  {symbol}  {path}:{line} (relative to index.tsv)\n")
                body.write("// Decompiled C. Types and calling conventions are inferred.\n\n")
                body.write(code + "\n")
            count = code.count("Could not recover jumptable")
            diagnostics += count
            writer.writerow(dict(row, patched=int(int(address, 16) in changed),
                                 warnings=code.count("WARNING:"), indirect_jumps=count,
                                 source=source, native_cpp=path, line=line, symbol=symbol))
            if module == "Kamek" and name.startswith("hook_"):
                hooks.append(f"- [{name}]({source}) · [C++]({path}#L{line})\n")

    if hooks:
        with (out / "hooks.md").open("x", encoding="utf-8") as listing:
            listing.write("# Patch targets in Code.pul\n\n")
            listing.write("Names identify the first observed patched caller or site for each target.\n\n")
            listing.writelines(hooks)
    print(f"{out}: {len(functions)} bodies, {len(changed)} patched functions, "
          f"{len(hooks)} hook labels, {diagnostics} indirect jump diagnostics")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("game", choices=["pal", "retro"])
    parser.add_argument("--ghidra", type=Path, default=BUILD / "decomp/tools/ghidra")
    parser.add_argument("--jobs", type=int, default=min(10, os.cpu_count() or 1))
    parser.add_argument("--out", type=Path, help="New output directory under build/")
    args = parser.parse_args()
    generated = BUILD / ("generated-rr" if args.game == "retro" else "generated")
    manifest = generated / "manifest.json"
    headless = args.ghidra / "support/analyzeHeadless"
    cli = ROOT / "target/release/redshell"
    for path in (headless, cli, manifest):
        if not path.is_file():
            parser.error(f"Missing {path}")
    out = (args.out or BUILD / "decomp" / args.game).resolve()
    if args.jobs < 1 or not out.is_relative_to(BUILD.resolve()) or out.exists():
        parser.error("Use positive --jobs and an unused --out directory under build/")
    out.mkdir(parents=True)
    subprocess.run([cli, "export-elf", manifest, "--out", out], check=True)
    project = out / "headless"
    project.mkdir()
    log = out / "decompiler.log"
    print(f"Running Ghidra. See {log}", flush=True)
    with log.open("w") as stream:
        subprocess.run([
            headless, project, "RedShell", "-import", out / "program.elf",
            "-processor", "PowerPC:BE:32:Gekko_Broadway", "-noanalysis",
            "-scriptPath", ROOT / "tools/ghidra", "-postScript", "RedShellDecompile.java",
            out, str(args.jobs), "-deleteProject",
        ], stdout=stream, stderr=subprocess.STDOUT, check=True)
    package(out, generated)


if __name__ == "__main__":
    main()
