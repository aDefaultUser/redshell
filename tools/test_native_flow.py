"""Synthetic lifted functions for control-flow recovery."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

if __package__:
    from .native_flow import recover
else:
    from native_flow import recover


_PRETEST = """    goto L_00000020;  // initial test
L_00000004:
    { const uint32_t ea = ctx.r[1] + 1; mem.write32(ea, ctx.r[3]); ctx.r[1] = ea; }
    if (ctx.cr[0] & CR_EQ) goto L_00000014;
    ctx.r[3] = ctx.r[3] + 2;
    goto L_00000018;  // join
L_00000014:
    ctx.r[3] = ctx.r[3] + 3;
L_00000018:
    ctx.lr = 4u; fn_00000080(ctx, mem);
L_00000020:
    ctx.cr[1] = ctx.r[3] >= 10 ? CR_EQ : 0;
    if (--ctx.ctr != 0 && !(ctx.cr[1] & CR_EQ)) goto L_00000004;  // test
    if (!(ctx.cr[0] & CR_EQ)) goto L_00000030;
    REDSHELL_MUSTTAIL return fn_00000080(ctx, mem);
L_00000030:
    return;
"""

_POSTTEST = """L_00000000:
    ctx.r[3] = ctx.r[3] + 1;
    if (ctx.cr[0] & CR_EQ) goto L_00000014;
    if (ctx.cr[1] & CR_EQ) goto L_00000010;
    mem.write32(ctx.r[3], ctx.ctr);
L_00000010:
    if (--ctx.ctr != 0) goto L_00000000;
L_00000014:
    return;
"""


class NativeFlowTests(unittest.TestCase):
    def test_nested_guards_keep_operations_and_comments(self):
        body = """    if (!(ctx.cr[0] & CR_LT)) goto L_00000010;  // outer
    ctx.lr = 8u; dispatch(ctx, mem, ctx.ctr);  // call
    if (--ctx.ctr == 0) goto L_00000010;  // inner
    REDSHELL_MUSTTAIL return lookup(ctx.ctr)(ctx, mem);
L_00000010:
    return;
"""
        self.assertEqual(recover(body), """    if (ctx.cr[0] & CR_LT) {  // outer
        ctx.lr = 8u; dispatch(ctx, mem, ctx.ctr);  // call
        if (!(--ctx.ctr == 0)) {  // inner
            REDSHELL_MUSTTAIL return lookup(ctx.ctr)(ctx, mem);
        }
    }
    return;
""")

    def test_diamond_and_loops(self):
        pre = recover(_PRETEST)
        self.assertIn("while (true) {  // initial test", pre)
        self.assertIn("} else {  // join", pre)
        self.assertEqual(pre.count("--ctx.ctr"), 1)
        self.assertIn("if (!(--ctx.ctr != 0 && !(ctx.cr[1] & CR_EQ))) break;  // test", pre)
        post = recover(_POSTTEST)
        self.assertIn("do {", post)
        self.assertIn("} while (--ctx.ctr != 0);", post)
        self.assertIn("break;", post)
        self.assertIn("continue;", post)
        for result in (pre, post):
            self.assertNotIn("goto ", result)
            self.assertIsNone(recover(result))

    def test_loop_with_exit_at_header(self):
        result = recover("""L_00000000:
    if (--ctx.ctr == 0) goto L_0000000C;
    ctx.r[3] = ctx.r[3] + 1;
    goto L_00000000;
L_0000000C:
    return;
""")
        self.assertIn("while (!(--ctx.ctr == 0)) {", result)

    def test_reject_non_improvements_and_crossing_edges(self):
        branch = "if (ctx.cr[0] & CR_EQ) goto L_00000010;\n"
        end = "L_00000010:\nreturn;\n"
        for body in (
            "return;  // goto L_00000010;\n", "goto L_00000010;\n" + end,
            branch + end, branch + ";\n" + end, branch + "return;\n",
            branch + "return;\n" + end + end,
            branch + "if (ctx.cr[1] & CR_EQ) goto L_00000018;\n" + end + "L_00000018:\nreturn;\n",
            "if (other()) goto L_00000010;\nreturn;\n" + end,
        ):
            with self.subTest(body=body):
                self.assertIsNone(recover(body))

    def test_reject_unsupported_scopes_and_hidden_jumps(self):
        for line in (
            "const uint32_t local = 0;", "if (ctx.cr[0]) {", "ctx.lr = 4; goto L_00000020;",
            "switch (ctx.ctr) { default: goto L_00000020; }",
            "ctx.lr = 4; if (ctx.branch_return != 0) { goto L_00000020; }",
            "ctx.lr = 4; /*", "ctx.lr = 4;  // splice " + "\\", "#define TEST 1",
        ):
            with self.subTest(line=line):
                self.assertIsNone(recover(_PRETEST.replace("    ctx.lr = 4u; fn_00000080(ctx, mem);", line)))

    @unittest.skipUnless(shutil.which("clang++"), "requires Clang for musttail")
    def test_cpp20_state_matches_original(self):
        source = """
#include <cstdint>
#define REDSHELL_MUSTTAIL [[clang::musttail]]
constexpr unsigned CR_EQ = 2;
struct Context {
    unsigned r[4]{}, cr[2]{}, ctr{}, lr{};
    bool operator==(const Context&) const = default;
};
struct Memory {
    unsigned words[32]{};
    void write32(unsigned i, unsigned x) { words[i] = x; }
    bool operator==(const Memory&) const = default;
};
void fn_00000080(Context& ctx, Memory&) { ++ctx.lr; }
"""
        for i, body in enumerate((_PRETEST, _POSTTEST)):
            source += f"void before{i}(Context& ctx, Memory& mem) {{\n{body}}}\n"
            source += f"void after{i}(Context& ctx, Memory& mem) {{\n{recover(body)}}}\n"
        source += """
int main() {
    for (unsigned n = 1; n <= 16; ++n) {
        for (unsigned bits = 0; bits < 4; ++bits) {
            Context a{};
            a.ctr = n;
            a.cr[0] = bits & 1 ? CR_EQ : 0;
            a.cr[1] = bits & 2 ? CR_EQ : 0;
            Context b = a;
            Memory x{}, y{};
            before0(a, x); after0(b, y);
            if (a != b || x != y) return 1;
            a.ctr = b.ctr = n;
            a.cr[1] = b.cr[1] = bits & 2 ? CR_EQ : 0;
            before1(a, x); after1(b, y);
            if (a != b || x != y) return 2;
        }
    }
}
"""
        with tempfile.TemporaryDirectory() as folder:
            binary = Path(folder) / "flow"
            subprocess.run(["clang++", "-std=c++20", "-x", "c++", "-", "-o", binary],
                           input=source, text=True, check=True)
            subprocess.run([binary], check=True, timeout=5)


if __name__ == "__main__":
    unittest.main()
