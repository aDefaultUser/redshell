#!/usr/bin/env python3
"""Build an indexed, compilable C++ tree from a RedShell lift."""

import argparse
from collections import Counter
import csv
import filecmp
import hashlib
from pathlib import Path
import re
import shutil
from tempfile import TemporaryDirectory
import textwrap

if __package__:
    from . import native_flow, native_leaves, native_names, native_spills
else:
    import native_flow, native_leaves, native_names, native_spills


FUNCTION = re.compile(
    r"^void fn_([0-9A-F]{8})\(PpcContext& ctx, Memory& mem\) \{"
    r"(?: hle_call\(\d+, ctx, mem\); \}|\n(.*?)^\})$",
    re.M | re.S,
)
TAIL = re.compile(r"    REDSHELL_MUSTTAIL return (?:fn_[0-9A-F]{8}|lookup\(ctx\.ctr\))"
                  r"\(ctx, mem\);(?:  //[^\n\\]*)?\n")
SUPPORT = ("CMakeLists.txt", "functions.h", "guest_layout.cpp", "dispatch_table.cpp",
           "lift_report.txt", "manifest.json")


def read_entries(source, symbols):
    table = (source / "dispatch_table.cpp").read_text()
    entries = re.findall(r"\{0x([0-9A-F]{8})u, &fn_\1\}", table)
    if not entries or entries != sorted(set(entries)):
        raise ValueError("empty, duplicate or unsorted function table")
    names = {}
    with (source / "lift_report.txt").open() as report:
        next(report, None)
        for line in report:
            if not line.strip() or line.startswith("#"):
                break
            address, _, _, name = line.strip().split(maxsplit=3)
            if address in names:
                raise ValueError(f"duplicate lift report entry: {address}")
            names[address] = "fn_" + address if name == "-" else name
    if sorted(names) != entries:
        raise ValueError("lift report and dispatch table disagree")
    if symbols:
        exported = {}
        with symbols.open() as file:
            for row in csv.DictReader(file, delimiter="\t"):
                if row["address"] in exported or not row["name"]:
                    raise ValueError(f"invalid symbol entry: {row['address']}")
                exported[row["address"]] = row["name"]
        if exported.keys() != names.keys():
            raise ValueError("symbol file and dispatch table disagree")
        return exported
    return names


def read_overrides(directory):
    overrides = {}
    if directory:
        for path in directory.iterdir():
            if path.suffix.lower() != ".inc":
                continue
            if not re.fullmatch(r"[0-9A-F]{8}\.inc", path.name):
                raise ValueError(f"invalid override filename: {path}")
            overrides[path.stem] = path
        if not overrides:
            raise ValueError(f"no overrides found in {directory}")
    return overrides


def read_modules(directory, variant):
    """Collect a build's adapters separately from its older inline replacements."""
    if variant not in ("pal", "retro"):
        raise ValueError("--modules requires --variant pal or retro")
    adapters = {}
    for module in sorted(directory.iterdir()):
        if not module.is_dir():
            continue
        for group in ("shared", variant):
            folder = module / group
            if not folder.is_dir() or not any(folder.iterdir()):
                continue
            if not re.fullmatch(r"[a-z][a-z0-9_]*", module.name):
                raise ValueError(f"invalid module name: {module}")
            header = module / f"{module.name}.hpp"
            if not header.is_file():
                raise ValueError(f"missing module header: {header}")
            for address, path in read_overrides(folder).items():
                if address in adapters:
                    raise ValueError(f"duplicate module adapters: {adapters[address]} and {path}")
                adapters[address] = path
    if not adapters:
        raise ValueError(f"no module adapters for {variant} in {directory}")
    return adapters


def recover(address, body, override, name, spill):
    if body is None:
        if override:
            raise ValueError(f"cannot override host wrapper: {override}")
        return "host", name, "", None, ""
    digest = hashlib.sha256(body.encode()).hexdigest()
    if override:
        header, _, rest = override.read_text().partition("\n")
        if header != "// original-sha256: " + digest:
            raise ValueError(f"override does not match lifted body: {override}")
        label, _, code = rest.partition("\n")
        if not re.fullmatch(r"// [A-Za-z_]\w*", label) or not code.strip():
            raise ValueError(f"expected // Name and function body: {override}")
        code = textwrap.indent(textwrap.dedent(code).strip("\n"), "    ") + "\n"
        return "manual", label[3:], "", code, digest
    if spill:
        label, code = spill
        return "registers", label, "", code, digest
    if "goto " in body:
        structured = native_flow.recover(body)
        if structured:
            return "structured", name, "", structured, digest
    else:
        label = re.sub(r"[^a-zA-Z0-9]+", "_", name).strip("_")
        if label.startswith(("fn_", "Kamek_")):
            label = ""
        helper_name = f"native_{label}_{address}" if label else f"native_{address}"
        # Recover argument preparation separately. Keep the jump and its ABI intact.
        last = body.rfind("\n", 0, -1) + 1
        tail = body[last:] if TAIL.fullmatch(body[last:]) else ""
        expression = native_leaves.extract(body[:last] + "    return;\n" if tail else body, helper_name)
        if expression:
            helper, adapter = expression
            if tail:
                return "tail", name, helper, adapter + tail, digest
            return "helper" if helper else "expression", name, helper, adapter, digest
    return "lifted", name, "", body, digest


def transform(shard, names, overrides, index, modules):
    text = shard.read_text()
    parts = []
    start, line = 0, 1
    matches = list(FUNCTION.finditer(text))
    headers = sorted({modules[m[1]] for m in matches if m[1] in modules})
    for module in headers:
        parts.append(f'#include "{module}/{module}.hpp"\n')
        line += 1
    spills = native_spills.recover([match.groups() for match in matches], overrides)
    for match in matches:
        address, original = match.groups()
        if address in index or address not in names:
            raise ValueError(f"duplicate or unexpected function in {shard}: {address}")
        symbol = names[address]
        kind, name, helper, body, digest = recover(
            address, original, overrides.pop(address, None), native_names.display_name(symbol), spills.get(address))
        if address in modules:
            kind = "module"
        prefix = text[start:match.start()]
        if kind not in ("host", "lifted") or name != symbol:
            # Only emit a single line even if a symbol file contains punctuation.
            prefix += f"// {kind} | {' '.join(name.split())} [{address}]\n"
        line += prefix.count("\n")
        helper_line = line if helper else ""
        line += helper.count("\n")
        index[address] = (kind, name, symbol, shard.name, line, helper_line, digest)
        function = match[0]
        if body is not None:
            function = text[match.start():match.start(2)] + body + "}"
        parts.extend((prefix, helper, function))
        line += function.count("\n")
        start = match.end()
    parts.append(text[start:])
    return "".join(parts)


def generate(source, out, overrides=None, symbols=None, modules=None, variant=None):
    source, out = source.resolve(), out.resolve()
    if source == out or source in out.parents or out in source.parents:
        raise ValueError("use a separate output directory outside the lift")
    if (source / ".redshell-recovery").exists():
        raise ValueError("use the original lift as input")
    if out.exists() and any(out.iterdir()) and not (out / ".redshell-recovery").is_file():
        raise ValueError(f"refusing to overwrite unrelated output: {out}")
    names = read_entries(source, symbols)
    replacements = read_overrides(overrides)
    module_names = {}
    if modules is not None:
        modules = modules.resolve()
        if modules == out or out in modules.parents or modules in out.parents:
            raise ValueError("keep maintained modules separate from generated output")
        adapters = read_modules(modules, variant)
        module_names = {address: path.parent.parent.name for address, path in adapters.items()}
        replacements.update(adapters)
    index = {}
    out.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=out.parent) as tmp:
        stage = Path(tmp)
        for name in SUPPORT:
            shutil.copyfile(source / name, stage / name)
        layout = (stage / "guest_layout.cpp").read_text()
        for filename in set(re.findall(r'"([^"\n]+\.bin)"', layout)):
            if "/" in filename or "\\" in filename or Path(filename).name != filename:
                raise ValueError(f"invalid module filename: {filename}")
            shutil.copyfile(source / filename, stage / filename)
        # A new lift can leave obsolete shards on disk. Follow the build list.
        cmake = (source / "CMakeLists.txt").read_text()
        if modules is not None:
            # Keep the maintained headers live so Ninja tracks edits without regenerating the lift.
            include = modules.as_posix()
            if any(token in include for token in ("]===]", ";", "$<", "\n", "\r")):
                raise ValueError(f"unsupported CMake include path: {modules}")
            (stage / "CMakeLists.txt").write_text(
                cmake + f"\ntarget_include_directories(redshell_guest PRIVATE [===[{include}]===])\n"
                "target_compile_options(redshell_guest PRIVATE -ffp-contract=off)\n")
        for filename in re.findall(r"^\s*(shard_\d+\.cpp)\s*$", cmake, re.M):
            code = transform(source / filename, names, replacements, index, module_names)
            (stage / filename).write_text(code)
        if index.keys() != names.keys():
            raise ValueError(f"missing definitions for {len(names) - len(index)} dispatch entries")
        if replacements:
            raise ValueError(f"unknown overrides: {', '.join(sorted(replacements))}")
        with (stage / "index.tsv").open("w", newline="") as file:
            writer = csv.writer(file, delimiter="\t", lineterminator="\n")
            fields = ("address", "kind", "name", "symbol", "source", "line", "helper_line", "original_sha256")
            writer.writerow((*fields, "module") if modules else fields)
            for address in sorted(index):
                row = (address, *index[address])
                writer.writerow((*row, module_names.get(address, "")) if modules else row)

        # Validate the whole tree before publishing. Preserve unchanged mtimes for Ninja.
        out.mkdir(exist_ok=True)
        (out / ".redshell-recovery").touch()
        for item in stage.iterdir():
            dest = out / item.name
            if not dest.is_file() or not filecmp.cmp(item, dest, shallow=False):
                item.replace(dest)
    return Counter(row[0] for row in index.values())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="directory produced by redshell lift")
    parser.add_argument("--out", required=True, type=Path, help="dedicated source output directory")
    parser.add_argument("--overrides", type=Path, help="directory of trusted, checked local C++ bodies")
    parser.add_argument("--symbols", type=Path, help="optional functions.tsv from export-elf")
    parser.add_argument("--modules", type=Path, help="maintained C++ modules with checked local adapters")
    parser.add_argument("--variant", choices=("pal", "retro"), help="which module adapters to select")
    args = parser.parse_args()
    try:
        counts = generate(args.source, args.out, args.overrides, args.symbols, args.modules, args.variant)
    except (OSError, ValueError, KeyError) as error:
        parser.error(str(error))
    print(f"{args.out}: {sum(counts.values())} entries")
    for kind, count in sorted(counts.items()):
        print(f"  {kind}: {count}")


if __name__ == "__main__":
    main()
