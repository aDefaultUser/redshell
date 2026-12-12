"""Exercise the native source generator without disc data."""

import csv
import hashlib
from pathlib import Path
import tempfile
import unittest

if __package__:
    from .recover_native import generate
else:
    from recover_native import generate


LEAF = """    ctx.r[3] = mem.read32(ctx.r[3] + 4);
    return;
"""
SHARD = """void fn_00001000(PpcContext& ctx, Memory& mem) {
""" + LEAF + """}
void fn_00001008(PpcContext& ctx, Memory& mem) {
    if (ctx.cr[0] & CR_EQ) goto L_00001010;
    ctx.r[3] = 1u;
L_00001010:
    return;
}
void orig_00001014(PpcContext& ctx, Memory& mem) {
    return;
}
void fn_00001014(PpcContext& ctx, Memory& mem) { hle_call(0, ctx, mem); }
void fn_00001018(PpcContext& ctx, Memory& mem) {
    REDSHELL_MUSTTAIL return fn_00001000(ctx, mem);
}
void fn_0000101C(PpcContext& ctx, Memory& mem) {
    ctx.r[3] = add_carry(ctx, ctx.r[3], 1u, 0);
    return;
}
"""


class RecoverNativeTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        root = Path(temp.name)
        self.source, self.out, self.overrides = root / "lift", root / "src", root / "overrides"
        self.source.mkdir()
        self.overrides.mkdir()
        self.shard = self.source / "shard_0000.cpp"
        self.shard.write_text(SHARD)
        self.entries = ["00001000", "00001008", "00001014", "00001018", "0000101C"]
        (self.source / "CMakeLists.txt").write_text("    shard_0000.cpp\n")
        (self.source / "manifest.json").write_text("{}")
        (self.source / "functions.h").touch()
        (self.source / "guest_layout.cpp").write_text('{"sample", "sample.00001000.bin"}\n')
        (self.source / "sample.00001000.bin").write_bytes(b"sample")
        (self.source / "unrelated.bin").touch()
        (self.source / "shard_0001.cpp").write_text("obsolete")
        (self.source / "dispatch_table.cpp").write_text(
            "".join(f"    {{0x{addr}u, &fn_{addr}}},\n" for addr in self.entries))
        (self.source / "lift_report.txt").write_text(
            "# functions: start bound instructions name\n"
            "00001000 00001008 2 get__4NodeCFv\n"
            "00001008 00001014 3 -\n"
            "00001014 00001018 1 host\n"
            "00001018 0000101C 1 jump\n"
            "0000101C 00001024 2 add\n\n# jump tables\n")

    def index(self):
        with (self.out / "index.tsv").open() as file:
            return {r["address"]: r for r in csv.DictReader(file, delimiter="\t")}

    def test_complete_index_and_incremental_generation(self):
        counts = generate(self.source, self.out)
        self.assertEqual(counts, dict(helper=1, structured=1, host=1, lifted=1, expression=1))
        self.assertEqual(self.shard.read_text(), SHARD)
        self.assertEqual((self.out / "sample.00001000.bin").read_bytes(), b"sample")
        self.assertFalse((self.out / "unrelated.bin").exists())
        self.assertFalse((self.out / "shard_0001.cpp").exists())
        index = self.index()
        self.assertEqual(list(index), self.entries)
        path = self.out / self.shard.name
        text = path.read_text()
        lines = text.splitlines()
        for address, row in index.items():
            self.assertTrue(lines[int(row["line"]) - 1].startswith(f"void fn_{address}("))
        self.assertIn("void orig_00001014", text)
        self.assertIn("hle_call(0, ctx, mem);", text)
        self.assertNotIn("goto", text)
        entry = index["00001000"]
        self.assertEqual(entry["name"], "Node::get")
        self.assertIn("native_Node_get_00001000(Memory& mem, uint32_t base)",
                      lines[int(entry["helper_line"]) - 1])
        self.assertEqual(entry["original_sha256"], hashlib.sha256(LEAF.encode()).hexdigest())
        stamp = path.stat().st_mtime_ns
        generate(self.source, self.out)
        self.assertEqual(path.stat().st_mtime_ns, stamp)

    def test_checked_override_and_stale_rejection(self):
        digest = hashlib.sha256(LEAF.encode()).hexdigest()
        (self.overrides / "00001000.inc").write_text(
            f"// original-sha256: {digest}\n// ReadField\nctx.r[3] = mem.read32(ctx.r[3] + 4u);\n")
        generate(self.source, self.out, self.overrides)
        entry = self.index()["00001000"]
        self.assertEqual((entry["kind"], entry["name"]), ("manual", "ReadField"))
        output = self.out / self.shard.name
        original = output.read_text()
        self.assertIn("+ 4u);", original)
        self.shard.write_text(SHARD.replace("+ 4", "+ 8"))
        with self.assertRaisesRegex(ValueError, "does not match"):
            generate(self.source, self.out, self.overrides)
        self.assertEqual(output.read_text(), original)

    def test_tail_uses_updated_arguments_once(self):
        jump = "    REDSHELL_MUSTTAIL return fn_00001000(ctx, mem);"
        self.shard.write_text(SHARD.replace(jump, "    ctx.r[3] = ctx.r[3] + 4;\n" + jump))
        generate(self.source, self.out)
        self.assertEqual(self.index()["00001018"]["kind"], "tail")
        text = (self.out / self.shard.name).read_text()
        self.assertIn("ctx.r[3] = native_jump_00001018(ctx.r[3]);\n" + jump, text)
        self.assertEqual(text.count(jump), 1)

    def test_reject_invalid_override(self):
        for name, error in [("00001014.inc", "host"), ("00001020.inc", "unknown"),
                            ("0000101c.inc", "filename"), ("00001000.inc", "does not match")]:
            with self.subTest(name=name):
                path = self.overrides / name
                path.write_text("return;\n")
                with self.assertRaisesRegex(ValueError, error):
                    generate(self.source, self.out, self.overrides)
                path.unlink()
                self.assertFalse(self.out.exists())

    def test_reject_missing_or_duplicate_definition(self):
        for text in (SHARD + SHARD, SHARD.replace("void fn_00001000", "void renamed")):
            self.shard.write_text(text)
            with self.assertRaises(ValueError):
                generate(self.source, self.out)
            self.assertFalse(self.out.exists())

    def test_optional_exported_symbols(self):
        symbols = self.source / "functions.tsv"
        symbols.write_text("address\tname\n" + "".join(f"{a}\thook_run_{a}\n" for a in self.entries))
        generate(self.source, self.out, symbols=symbols)
        self.assertEqual(self.index()["00001000"]["name"], "hook_run")
        symbols.write_text("address\tname\n00001000\told\n")
        with self.assertRaisesRegex(ValueError, "symbol file"):
            generate(self.source, self.out, symbols=symbols)

    def test_protect_source_and_unrelated_output(self):
        (self.overrides / "notes").touch()
        for path in (self.source, self.source / "src", self.overrides):
            with self.assertRaises(ValueError):
                generate(self.source, path)


if __name__ == "__main__":
    unittest.main()
