"""Synthetic save and restore helpers with multiple entry points."""

import unittest

if __package__:
    from .native_spills import recover
else:
    from native_spills import recover


class RegisterTransferTests(unittest.TestCase):
    def test_fold_complete_chain_only(self):
        first = ("00001100", """    mem.write32(ctx.r[11] - 12, ctx.r[29]);
    REDSHELL_MUSTTAIL return fn_00001104(ctx, mem);
""")
        last = ("00001104", """    mem.write32(ctx.r[11] - 8, ctx.r[30]);
    mem.write32(ctx.r[11] - 4, ctx.r[31]);
    return;
""")
        result = recover([first, last], {})
        self.assertEqual(result["00001100"], ("SaveGpr29To31", "    stmw(ctx, mem, ctx.r[11] - 12u, 29);\n"))
        self.assertEqual(result["00001104"][0], "SaveGpr30To31")
        self.assertEqual(recover([first, last], {"00001104"}), {})
        self.assertEqual(recover([first], {}), {})
        self.assertNotIn("00001100", recover([first, ("00001108", last[1])], {}))
        for changed in (last[1].replace(" - 4", " - 8"), last[1].replace("[31]", "[29]"),
                        last[1].replace("return;", "ctx.lr = 0;\n    return;")):
            self.assertEqual(recover([first, (last[0], changed)], {}), {})

    def test_preserve_float_second_lane(self):
        result = recover([("00001200", """    ctx.f[30].ps0 = mem.read_f64(ctx.r[11] - 16);
    ctx.f[31].ps0 = mem.read_f64(ctx.r[11] - 8);
    return;
""")], {})
        name, code = result["00001200"]
        self.assertEqual(name, "RestoreFpr30To31")
        self.assertIn("ctx.f[reg].ps0 = mem.read_f64(ctx.r[11] - 8u * (32 - reg));", code)
        self.assertNotIn("ps1", code)


if __name__ == "__main__":
    unittest.main()
