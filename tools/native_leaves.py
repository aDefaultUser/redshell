"""Recover straight-line integer expressions from RedShell's generated C++."""

from collections import Counter
from dataclasses import dataclass
import operator
import re


_REG = r"ctx\.r\[(?:[0-9]|[12][0-9]|3[01])\]"
_IMM = r"(?:0x[0-9a-fA-F]{1,8}|0|[1-9][0-9]{0,9})u?"
_ATOM = rf"(?:{_REG}|{_IMM})"
_ADDRESS = rf"(?:{_REG} [+-] {_ATOM}|{_ATOM})"
_SHIFT = r"(?:[0-9]|[12][0-9]|3[01])"
_READ = rf"mem\.read(8|16|32)\(({_ADDRESS})\)"
_UNARY = rf"(extsh|extsb|bswap16|bswap32|cntlzw)\(({_REG}|{_READ})\)"
_INSERT = rf"\(((?:{_REG}|rotl\({_REG}, {_SHIFT}\)) & {_IMM})\) \| \(({_REG} & {_IMM})\)"
_ADD_FLAGS = rf"(add_carry|add_overflow|add_carry_overflow)\(ctx, (~?{_REG}), ({_ATOM}), (ctx\.xer_ca|[01])\)"
_STORE = rf"mem\.write(8|16|32)\(({_ADDRESS}), ({_REG}|bswap(?:16|32)\({_REG}\))\)"
_COMPARE = rf"ctx\.cr\[([0-7])\] = (cmp_signed|cmp_unsigned)\(ctx, ({_REG}), ({_ATOM}|-[1-9][0-9]{{0,4}})\)"
_BINARY = {
    "+": (operator.add, "sum"), "-": (operator.sub, "difference"),
    "*": (operator.mul, "product"), "&": (operator.and_, "masked"),
    "|": (operator.or_, "combined"), "^": (operator.xor, "bits"),
    "<<": (operator.lshift, "shifted"), ">>": (operator.rshift, "shifted"),
}


class _Unsupported(Exception):
    pass


@dataclass(eq=False)
class _Value:
    """One definition. Even identical-looking reads must remain distinct."""

    code: str
    args: tuple
    role: str
    effect: bool = False
    number: int | None = None


class _Leaf:
    def __init__(self):
        self.steps = []
        self.registers = {}
        self.outputs = {}

    def define(self, code, *args, role="value", effect=False, number=None):
        value = _Value(code, args, role, effect, number)
        self.steps.append(value)
        return value

    def literal(self, number, role="literal"):
        number &= 0xFFFFFFFF
        code = f"{number}u" if number < 256 else f"0x{number:X}u"
        return self.define(code, role=role, number=number)

    def atom(self, text):
        if re.fullmatch(_REG, text):
            if text not in self.registers:
                self.registers[text] = self.define(text, role="input")
            return self.registers[text]
        if re.fullmatch(_IMM, text):
            number = int(text.removesuffix("u"), 0)
            if number <= 0x7FFFFFFF or (number <= 0xFFFFFFFF and text.endswith("u")):
                return self.literal(number)
        raise _Unsupported

    def binary(self, op, left, right):
        operation, role = _BINARY[op]
        if op in ("<<", ">>") and (right.number is None or right.number >= 32):
            raise _Unsupported
        if left.number is not None and right.number is not None:
            return self.literal(operation(left.number, right.number), "constant")
        if op in ("+", "-") and right.number is not None and left.code in ("{} + {}", "{} - {}"):
            base, displacement = left.args
            if displacement.number is not None:
                amount = displacement.number if left.code == "{} + {}" else -displacement.number
                total = operation(amount, right.number)
                return self.define("{} + {}" if total >= 0 else "{} - {}", base,
                                   self.literal(abs(total)), role="address")
        if op == ">>" and right.number == 5 and left.code == "cntlzw({})":
            return self.define("static_cast<uint32_t>({} == 0u)", *left.args, role="isZero")
        if op == ">>" and right.number == 31 and left.code == "{} | {}":
            # For nonzero x, either x or its unsigned negation has the high bit set.
            for negated, value in (left.args, reversed(left.args)):
                if negated.code == "{} - {}" and negated.args[0].number == 0 and negated.args[1] is value:
                    return self.define("static_cast<uint32_t>({} != 0u)", value, role="nonzero")
        return self.define("{} " + op + " {}", left, right, role=role)

    def address(self, text):
        if match := re.fullmatch(rf"({_REG}) ([+-]) ({_ATOM})", text):
            base, offset = self.atom(match[1]), self.atom(match[3])
            base.role = "base"
            if offset.number is None:
                offset.role = "offset"
            return self.binary(match[2], base, offset)
        address = self.atom(text)
        address.role = "address"
        return address

    def expression(self, text):
        if match := re.fullmatch(_READ, text):
            role = {"8": "byte", "16": "halfword", "32": "word"}[match[1]]
            return self.define("mem.read" + match[1] + "({})", self.address(match[2]),
                               role=role, effect=True)
        if match := re.fullmatch(_UNARY, text):
            return self.define(match[1] + "({})", self.expression(match[2]))
        if match := re.fullmatch(rf"({_REG}|0u) (<<|>>|[+*^&|-]) (~?{_REG}|{_IMM})", text):
            return self.binary(match[2], self.atom(match[1]), self.expression(match[3]))
        if match := re.fullmatch(rf"~({_REG})", text):
            return self.define("~{}", self.atom(match[1]), role="inverted")
        if match := re.fullmatch(_INSERT, text):
            return self.binary("|", self.expression(match[1]), self.expression(match[2]))
        if match := re.fullmatch(rf"rotl\(({_REG}), ({_REG}|{_SHIFT})\)(?: & ({_IMM}))?", text):
            source, amount = self.atom(match[1]), self.atom(match[2])
            mask = self.atom(match[3]) if match[3] else None
            shift = amount.number
            # A mask selecting just one side of a rotation makes it a plain shift.
            if mask and shift is not None and 0 < shift < 32 and mask.number < (1 << shift):
                rotated = self.binary(">>", source, self.literal(32 - shift))
            elif mask and shift is not None and shift < 32 and mask.number % (1 << shift) == 0:
                rotated = self.binary("<<", source, amount)
            else:
                rotated = self.define("rotl({}, {})", source, amount, role="rotated")
            return self.binary("&", rotated, mask) if mask else rotated
        if match := re.fullmatch(rf"(slw|srw|mulhw|mulhwu|divw|divwu)\(({_REG}), ({_REG})\)", text):
            return self.define(match[1] + "({}, {})", self.atom(match[2]), self.atom(match[3]))
        if match := re.fullmatch(rf"(srawi?)\(ctx, ({_REG}), ({_SHIFT}|{_REG})\)", text):
            if match[1] == "srawi" and not re.fullmatch(_SHIFT, match[3]):
                raise _Unsupported
            return self.define(match[1] + "(ctx, {}, {})", self.atom(match[2]),
                               self.atom(match[3]), role="shifted", effect=True)
        if match := re.fullmatch(_ADD_FLAGS, text):
            return self.define(match[1] + "(ctx, {}, {}, " + match[4] + ")",
                               self.expression(match[2]), self.atom(match[3]), role="sum", effect=True)
        return self.atom(text)

    def statement(self, text):
        if match := re.fullmatch(rf"({_REG}) = (.+)", text):
            self.outputs[match[1]] = self.registers[match[1]] = self.expression(match[2])
        elif match := re.fullmatch(_STORE, text):
            address, value = self.address(match[2]), self.expression(match[3])
            if value.role == "input":
                value.role = "value"
            self.define("mem.write" + match[1] + "({}, {})", address, value, effect=True)
        elif match := re.fullmatch(rf"ctx\.update_cr0\(({_REG})\)", text):
            self.define("ctx.update_cr0({})", self.atom(match[1]), effect=True)
        elif match := re.fullmatch(_COMPARE, text):
            right = self.literal(int(match[4])) if match[4].startswith("-") else self.atom(match[4])
            self.define(f"ctx.cr[{match[1]}] = {match[2]}(ctx, {{}}, {{}})", self.atom(match[3]),
                        right, effect=True)
        else:
            raise _Unsupported

    def parts(self):
        # Count live uses backwards, keeping every memory operation and flag update
        # in program order, even if the result is subsequently overwritten.
        uses = Counter(self.outputs.values())
        for step in reversed(self.steps):
            if uses[step] or step.effect:
                uses.update(step.args)

        inputs, statements = [], []
        names = Counter()
        expressions = {}
        final = set(self.outputs.values())
        for step in self.steps:
            if not uses[step] and not step.effect:
                continue
            args = [expressions[arg] for arg in step.args]
            if step.code.startswith("mem.") and args[0].startswith("("):
                args[0] = args[0][1:-1]
            code = step.code.format(*args)
            if not uses[step]:
                statements.append(code + ";")
                continue
            if step.number is not None and (step not in final or step.role == "literal"):
                expressions[step] = code
                continue
            if step.args and uses[step] == 1 and not step.effect and step not in final and len(code) <= 60:
                expressions[step] = "(" + code + ")" if step.code.startswith("{} ") else code
                continue
            role = "result" if step is self.outputs.get("ctx.r[3]") else step.role
            names[role] += 1
            name = role if names[role] == 1 else role + str(names[role])
            expressions[step] = name
            if not step.args and step.number is None:
                inputs.append((name, code))
            else:
                qualifier = "constexpr" if step.number is not None else "const"
                statements.append(f"{qualifier} uint32_t {name} = {code};")
        outputs = {register: expressions[value] for register, value in self.outputs.items()}
        return inputs, statements, outputs


def _parse(body):
    body = body.replace("\r\n", "\n")
    if "\\" in body or "\r" in body:  # A line splice can extend a // comment.
        return None
    leaf = _Leaf()
    returned = False
    try:
        for line in body.split("\n"):
            code = line.partition("//")[0].strip()
            if not code:
                continue
            if returned or not code.endswith(";"):
                return None
            for statement in code[:-1].split(";"):
                statement = statement.strip()
                if returned:
                    return None
                if statement == "return":
                    returned = True
                elif statement:
                    leaf.statement(statement)
    except _Unsupported:
        return None
    if not returned or not any(s.effect or s.args or s.role == "constant" for s in leaf.steps):
        return None
    return leaf.parts()


def _lines(*groups):
    return "\n\n".join("\n".join("    " + line for line in group) for group in groups if group) + "\n"


def _render(inputs, statements, outputs):
    return _lines([f"const uint32_t {name} = {reg};" for name, reg in inputs], statements,
                  [f"{reg} = {value};" for reg, value in outputs.items()])


def recover(body: str) -> str | None:
    """Return replacement statements only for a fully recognized integer leaf."""
    parts = _parse(body)
    if parts:
        return ("\n" if body.startswith("\n") else "") + _render(*parts)
    return None


def extract(body: str, name: str) -> tuple[str, str] | None:
    """Separate a register-independent calculation from its guest calling convention."""
    parts = _parse(body)
    if not parts:
        return None
    inputs, statements, outputs = parts
    # Carry, overflow and comparison helpers observe or mutate CPU flags.
    if any("ctx" in line for line in statements):
        return "", _render(*parts)

    parameters = [f"uint32_t {param}" for param, _ in inputs]
    arguments = [reg for _, reg in inputs]
    if any("mem." in line for line in statements):
        parameters.insert(0, "Memory& mem")
        arguments.insert(0, "mem")
    call = f"{name}({', '.join(arguments)})"
    if not outputs:
        result = "void"
        adapter = [call + ";"]
    elif len(outputs) == 1:
        result = "uint32_t"
        reg, value = next(iter(outputs.items()))
        statements.append(f"return {value};")
        adapter = [f"{reg} = {call};"]
    else:
        # Scratch registers can be live on return, including at patched call sites.
        result = f"std::array<uint32_t, {len(outputs)}>"
        statements.append("return {" + ", ".join(outputs.values()) + "};")
        adapter = [f"const auto values = {call};"]
        adapter.extend(f"{reg} = values[{i}];" for i, reg in enumerate(outputs))
    helper = f"static {result} {name}({', '.join(parameters)}) {{\n" + _lines(statements) + "}\n"
    return helper, _lines(adapter)
