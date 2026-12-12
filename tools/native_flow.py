"""Recover nested control flow from the line format in redshell-ppc's codegen.rs."""

import re
from typing import NamedTuple


_LABEL = re.compile(r"L_[0-9A-F]{8}")
_CALL = re.compile(r"fn_[0-9A-F]{8}\(ctx, mem\)")
_TAIL = re.compile(r"REDSHELL_MUSTTAIL return (?:fn_[0-9A-F]{8}|lookup\(ctx\.ctr\))\(ctx, mem\);")
_EA = re.compile(r"const uint32_t ea = ctx\.r\[\d+\](?: [+-] (?:\d+|0x[0-9A-F]+|ctx\.r\[\d+\]))?")
_BITS = {f"ctx.cr[{i}] & CR_{bit}" for i in range(8) for bit in ("LT", "GT", "EQ", "SO")}
_COUNTERS = {"--ctx.ctr != 0", "--ctx.ctr == 0"}
_CONDITIONS = _BITS | {f"!({bit})" for bit in _BITS} | _COUNTERS | {
    f"{counter} && {negate}({bit})" for counter in _COUNTERS for bit in _BITS for negate in ("", "!")
}
_OPERATIONS = (
    "ctx.", "mem.write", "dispatch(", "psq_load(", "psq_store(", "lmw(", "stmw(",
    "mtspr(", "mtmsr(", "mtfsf(", "dcbz(", "syscall(",
)


class _Unsupported(Exception):
    pass


class _Instruction(NamedTuple):
    code: str
    comment: str
    target: int | None = None
    condition: str | None = None


def _ordinary(code):
    # A lifted instruction is indivisible. Its temporaries must already have a
    # private scope, and every component must be a complete expression statement.
    if code in (";", "return;", "rfi(ctx, mem); return;") or _TAIL.fullmatch(code):
        return True
    if code.startswith("{ ") and code.endswith("; }"):
        declaration, _, code = code[2:-2].partition("; ")
        if not _EA.fullmatch(declaration) or not code.endswith(" = ea;"):
            return False
    if not code.endswith(";") or any(c in code for c in "{}#\"'/") or "goto" in code:
        return False
    for part in code[:-1].split("; "):
        if not part.startswith(_OPERATIONS) and not _CALL.fullmatch(part):
            return False
        if ";" in part or part.count("(") != part.count(")") or part.count("[") != part.count("]"):
            return False
    return True


def _parse(body):
    labels = {}
    lines = []
    for raw in body.split("\n"):
        line = raw.strip()
        if not line:
            continue
        code = line.partition("//")[0].rstrip()
        if code.endswith(":") and _LABEL.fullmatch(code[:-1]):
            if code[:-1] in labels or line != code:
                raise _Unsupported
            labels[code[:-1]] = len(lines)
        else:
            lines.append((code, line[len(code):]))

    ops = []
    for code, comment in lines:
        condition = None
        statement = code
        if code.startswith("if ("):
            condition, _, statement = code[4:].partition(") ")
            if condition not in _CONDITIONS:
                raise _Unsupported
        if statement.startswith("goto ") and statement.endswith(";"):
            target = labels.get(statement[5:-1])
            if target is None or target >= len(lines):
                raise _Unsupported
            ops.append(_Instruction(code, comment, target, condition))
            continue
        if condition:
            if statement != "return;" and not (
                statement.startswith("{ ") and statement.endswith(" }") and _TAIL.fullmatch(statement[2:-2])
            ):
                raise _Unsupported
        elif not _ordinary(code):
            raise _Unsupported
        ops.append(_Instruction(code, comment))
    if set(labels.values()) != {op.target for op in ops if op.target is not None}:
        raise _Unsupported
    return ops


def _negate(condition):
    # Only a single CR bit test can start with '!'. Preserve CTR evaluation
    # and short-circuit order by negating compound predicates as a whole.
    return condition[2:-1] if condition.startswith("!(") else f"!({condition})"


class _Flow:
    def __init__(self, ops):
        self.ops = ops
        self.back = {op.target: i for i, op in enumerate(ops) if op.target is not None and op.target < i}
        self.lines = []
        self.depth = 0

    def emit(self, text, comment=""):
        self.lines.append("    " * self.depth + text + comment)

    def region(self, start, stop, exits, join=None):
        """Emit [start, stop). Only the innermost loop supplies break/continue.

        If an else separator at stop jumps to join, either address continues
        after this arm. No other edge may cross a region boundary.
        """
        self.depth += 1
        if self.depth > 24 or all(self.ops[j].code == ";" for j in range(start, stop)):
            raise _Unsupported
        i = start
        while i < stop:
            op = self.ops[i]
            last = self.back.get(i)
            if last is not None and last < stop:
                self.loop(i, last)
                i = last + 1
            elif op.target is None:
                self.emit(op.code, op.comment)
                i += 1
            elif op.target in exits:
                guard = f"if ({op.condition}) " if op.condition else ""
                self.emit(f"{guard}{exits[op.target]};", op.comment)
                i += 1
            elif op.condition:
                i = self.branch(i, stop, exits, join)
            else:
                i = self.pretest(i, stop)
        self.depth -= 1

    def loop(self, first, last):
        header, latch = self.ops[first], self.ops[last]
        if latch.condition:
            # A do-while continue must execute the latch, never skip its test.
            self.emit("do {")
            self.region(first, last, {last: "continue", last + 1: "break"})
            self.emit(f"}} while ({latch.condition});", latch.comment)
        else:
            body = first
            if header.condition and header.target == last + 1:
                self.emit(f"while ({_negate(header.condition)}) {{", header.comment)
                body += 1
            else:
                self.emit("while (true) {")
            self.region(body, last, {first: "continue", last + 1: "break"})
            self.emit("}", latch.comment)

    def pretest(self, i, stop):
        # The entry jump skips directly to the test. Move that whole region
        # before the body so its side effects run even on zero iterations.
        entry = self.ops[i]
        test = entry.target
        last = self.back.get(i + 1)
        if last is None or not i + 1 < test <= last < stop or not self.ops[last].condition:
            raise _Unsupported
        latch = self.ops[last]
        exits = {test: "continue", last + 1: "break"}
        if test == last:
            self.emit(f"while ({latch.condition}) {{", latch.comment)
        else:
            self.emit("while (true) {", entry.comment)
            self.region(test, last, exits)
            self.emit(f"    if ({_negate(latch.condition)}) break;", latch.comment)
        self.region(i + 1, test, exits)
        self.emit("}", entry.comment if test == last else "")
        return last + 1

    def branch(self, i, stop, exits, join):
        op = self.ops[i]
        target = stop if op.target == join else op.target
        if not i + 1 < target <= stop:
            raise _Unsupported
        separator = self.ops[target - 1]
        end = separator.target
        if end is not None and end == join:
            end = stop
        if separator.condition or end is None or not target < end <= stop:
            self.emit(f"if ({_negate(op.condition)}) {{", op.comment)
            self.region(i + 1, target, exits, join if target == stop else None)
            self.emit("}")
            return target

        # A jump around the second arm is the only permitted else separator.
        empty_first = target == i + 2
        if empty_first:
            self.emit(f"if ({op.condition}) {{", op.comment)
        else:
            self.emit(f"if ({_negate(op.condition)}) {{", op.comment)
            self.region(i + 1, target - 1, exits, separator.target)
            self.emit("} else {", separator.comment)
        self.region(target, end, exits, join if end == stop else None)
        self.emit("}", separator.comment if empty_first else "")
        return end


def recover(body: str) -> str | None:
    """Return statements only if all local jumps become structured control flow."""
    body = body.replace("\r\n", "\n")
    if "goto " not in body or "\\" in body or "\r" in body:
        return None
    try:
        ops = _parse(body)
        if not any(op.target is not None for op in ops):
            return None
        flow = _Flow(ops)
        flow.region(0, len(ops), {})
    except _Unsupported:
        return None
    return ("\n" if body.startswith("\n") else "") + "\n".join(flow.lines) + "\n"
