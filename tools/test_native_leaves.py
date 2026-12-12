"""Synthetic integer leaf recovery and differential tests."""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

if __package__:
    from .native_leaves import extract, recover
else:
    from native_leaves import extract, recover


class NativeLeavesTests(unittest.TestCase):
    def test_native_arguments_and_register_adapter(self):
        helper, adapter = extract("""
            ctx.r[4] = ctx.r[3] + 1;
            ctx.r[3] = ctx.r[4] * 3u;
            return;
        """, "calculate")
        self.assertNotIn("ctx", helper)
        self.assertIn("std::array<uint32_t, 2> calculate(uint32_t input)", helper)
        self.assertIn("return {sum, result};", helper)
        self.assertIn("calculate(ctx.r[3])", adapter)
        self.assertIn("ctx.r[4] = values[0];", adapter)
        self.assertIn("ctx.r[3] = values[1];", adapter)
        helper, adapter = extract("mem.write8(ctx.r[3], ctx.r[4]); return;", "set")
        self.assertIn("void set(Memory& mem, uint32_t address, uint32_t value)", helper)
        self.assertEqual(adapter.strip(), "set(mem, ctx.r[3], ctx.r[4]);")

    def test_cpu_flags_stay_in_the_adapter(self):
        body = "ctx.r[3] = add_carry(ctx, ctx.r[3], 1u, ctx.xer_ca); return;"
        helper, adapter = extract(body, "carry")
        self.assertEqual(helper, "")
        self.assertEqual(adapter, recover(body))

    def test_constant_folding_wraps_and_retains_scratch(self):
        result = recover("""
            ctx.r[9] = 0xFFFF0000u;  // high half
            ctx.r[3] = ctx.r[9] + 0x10003;
            ctx.r[3] = ctx.r[3] * 0x80000000u;
            return;
        """)
        self.assertIn("constexpr uint32_t result = 0x80000000u;", result)
        self.assertIn("ctx.r[9] = 0xFFFF0000u;", result)
        self.assertIn("ctx.r[3] = result;", result)
        self.assertNotIn(" * ", result)

    def test_indexed_load_and_bit_extraction(self):
        result = recover("""
            ctx.r[0] = ctx.r[4] << 2;
            ctx.r[3] = mem.read32(ctx.r[3] + ctx.r[0]);
            ctx.r[3] = rotl(ctx.r[3], 20) & 0xFFu;
            ctx.r[3] = cntlzw(ctx.r[3]);
            ctx.r[3] = ctx.r[3] >> 5;
            return;
        """)
        self.assertIn("mem.read32(base + offset)", result)
        self.assertIn("ctx.r[0] = offset;", result)
        self.assertIn(">> 12u", result)
        self.assertIn("== 0u", result)
        self.assertNotIn("rotl", result)
        self.assertNotIn("cntlzw", result)

    def test_overwritten_effects_remain_ordered(self):
        result = recover("""
            ctx.r[0] = mem.read8(ctx.r[3]);
            ctx.r[0] = add_carry(ctx, ctx.r[4], 1u, 0);
            mem.write8(ctx.r[3], ctx.r[4]);
            ctx.r[0] = mem.read8(ctx.r[3]);
            return;
        """)
        self.assertEqual(result.count("mem.read8("), 2)
        self.assertLess(result.index("mem.read8("), result.index("add_carry("))
        self.assertLess(result.index("add_carry("), result.index("mem.write8("))
        self.assertLess(result.index("mem.write8("), result.rindex("mem.read8("))

    def test_nonzero_idiom_requires_the_same_operand(self):
        body = """
            ctx.r[0] = 0u - ctx.r[4];
            ctx.r[0] = ctx.r[4] | ctx.r[0];
            ctx.r[3] = ctx.r[0] >> 31;
            return;
        """
        result = recover(body)
        self.assertIn("!= 0u", result)
        self.assertIn("ctx.r[0] = combined;", result)
        other = body.replace("0u - ctx.r[4]", "0u - ctx.r[5]")
        self.assertNotIn("!= 0u", recover(other))

    def test_rejects_incomplete_or_uncertain_bodies(self):
        prefix = "ctx.r[3] = ctx.r[4] + 1;\n"
        self.assertIsNone(recover(prefix))
        self.assertIsNone(recover("return;"))
        self.assertIsNone(recover("ctx.r[3] = 12u; return;"))
        for line in (
            "return;", "if (ctx.r[4]) return;", "goto L_00000000;", "L_00000000:",
            "fn_12345678(ctx, mem);", "ctx.r[3] = unknown(ctx.r[0]);",
            "ctx.r[0] = ctx.r[32];", "ctx.cr[8] = cmp_signed(ctx, ctx.r[3], 0);",
            "ctx.r[3] = ctx.r[3] >> 32;", "ctx.r[0] = srawi(ctx, ctx.r[0], 32);",
            "ctx.r[4] = 4294967296u;", "ctx.r[3] = 010u;", "ctx.r[0] = ctx.lr;",
            "ctx.r[3] = mem.read64(ctx.r[3]);", "mem.write32(ctx.r[3], ctx.r[4]++);",
            "ctx.r[0] = 1u; dispatch(ctx, mem, ctx.ctr);", "// line splice \\",
        ):
            with self.subTest(line=line):
                self.assertIsNone(recover(prefix + line + "\nreturn;"))

    def test_cpp_differential(self):
        compiler = shutil.which("clang++") or shutil.which("g++")
        if not compiler:
            self.skipTest("requires a C++20 compiler")
        body = """
            ctx.r[0] = mem.read16(ctx.r[3] + 2);
            ctx.r[8] = ctx.r[0] * 0xFFFF0001u;
            ctx.r[5] = ctx.r[8] << 17;
            ctx.r[6] = (rotl(ctx.r[5], 9) & 0xFFu) | (ctx.r[4] & 0xFFFFFF00u);
            mem.write32(ctx.r[3], ctx.r[6]);
            ctx.r[7] = extsh(mem.read16(ctx.r[3]));
            ctx.r[0] = srawi(ctx, ctx.r[7], 3);
            ctx.r[6] = add_carry_overflow(ctx, ~ctx.r[4], ctx.r[0], ctx.xer_ca);
            ctx.update_cr0(ctx.r[6]);
            ctx.cr[5] = cmp_signed(ctx, ctx.r[6], -7);
            ctx.r[0] = ctx.r[3];
            ctx.r[3] = mem.read8(ctx.r[3] + 1);
            ctx.r[3] = ctx.r[3] - ctx.r[6];
            mem.write16(ctx.r[0] + 1, ctx.r[3]);
            ctx.r[4] = cntlzw(ctx.r[3]);
            ctx.r[4] = ctx.r[4] >> 5;
            return;
        """
        result = recover(body)
        self.assertIsNotNone(result)
        source = """
            #include <redshell/ops.h>
            using namespace redshell;
            void original(PpcContext& ctx, Memory& mem) {
        """ + body + """
            }
            void recovered(PpcContext& ctx, Memory& mem) {
        """ + result + """
            }
            int main() {
                Memory mem;
                for (uint32_t i = 0; i < 512; ++i) {
                    PpcContext a;
                    for (auto& reg : a.r) reg = i * 0x9E3779B9u;
                    a.r[3] = 128;
                    a.xer_so = i & 1;
                    PpcContext b = a;
                    const uint32_t data = i * 0x1234567u;
                    mem.write32(128, data);
                    original(a, mem);
                    const auto expected = mem.read32(128);
                    mem.write32(128, data);
                    recovered(b, mem);
                    if (a.r != b.r || a.cr != b.cr || a.xer_word() != b.xer_word()
                        || mem.read32(128) != expected) return 1;
                }
            }
        """
        runtime = Path(__file__).resolve().parents[1] / "runtime"
        with tempfile.TemporaryDirectory() as directory:
            executable = Path(directory) / "leaf-test"
            subprocess.run([compiler, "-std=c++20", "-I", runtime / "include", runtime / "src/memory.cpp",
                            "-x", "c++", "-", "-o", executable], input=source, text=True, check=True)
            subprocess.run([executable], check=True)


if __name__ == "__main__":
    unittest.main()
