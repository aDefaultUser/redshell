"""Recognize the compiler's shared callee-save and restore entry points."""

import re


_TAIL = re.compile(r"REDSHELL_MUSTTAIL return fn_([0-9A-F]{8})\(ctx, mem\);")
_TRANSFERS = {
    "SaveGpr": "mem.write32(ctx.r[11] - {offset}, ctx.r[{reg}]);",
    "RestoreGpr": "ctx.r[{reg}] = mem.read32(ctx.r[11] - {offset});",
    "SaveFpr": "mem.write_f64(ctx.r[11] - {offset}, ctx.f[{reg}].ps0);",
    "RestoreFpr": "ctx.f[{reg}].ps0 = mem.read_f64(ctx.r[11] - {offset});",
}


def _render(kind, first):
    if kind.endswith("Gpr"):
        op = "lmw" if kind == "RestoreGpr" else "stmw"
        return f"    {op}(ctx, mem, ctx.r[11] - {4 * (32 - first)}u, {first});\n"
    transfer = _TRANSFERS[kind].format(reg="reg", offset="8u * (32 - reg)")
    return (f"    for (uint32_t reg = {first}; reg < 32; ++reg) {{\n"
            f"        {transfer}\n"
            "    }\n")


def recover(functions, overrides):
    """Merge only complete, contiguous chains whose last operation returns."""
    suffixes = {}
    for address, body in reversed(functions):
        if not body or address in overrides or "ctx.r[11] - " not in body or "\\" in body:
            continue
        lines = [line.partition("//")[0].strip() for line in body.splitlines()]
        if not 2 <= len(lines) <= 19:
            continue
        last = lines.pop()
        if last == "return;":
            kinds, end = _TRANSFERS, 32
        elif tail := _TAIL.fullmatch(last):
            # A split routine falls through to the very next instruction.
            if int(tail[1], 16) != int(address, 16) + len(lines) * 4 or tail[1] not in suffixes:
                continue
            kind, end = suffixes[tail[1]]
            kinds = [kind]
        else:
            continue
        first = end - len(lines)
        if first < 14:
            continue
        for kind in kinds:
            stride = 4 if kind.endswith("Gpr") else 8
            if all(code == _TRANSFERS[kind].format(reg=r, offset=stride * (32 - r))
                   for r, code in enumerate(lines, first)):
                suffixes[address] = kind, first
                break
    return {addr: (f"{kind}{first}To31", _render(kind, first))
            for addr, (kind, first) in suffixes.items()}
