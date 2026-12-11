// Executes code lifted by `redshell lift` from the hand-assembled program in
// crates/redshell-ppc/tests/sample_guest.rs (fixtures/sample_guest).
#include <gtest/gtest.h>

#include "fixtures/sample_guest/functions.h"

using namespace redshell;
using namespace redshell::guest;

namespace {

class LiftedSample : public ::testing::Test {
protected:
    void SetUp() override {
        register_functions();
        ctx.r[1] = 0x80400000;  // stack pointer
        // The switch table lives in the guest's data section.
        mem.write32(0x80004000, 0x800030E0);
        mem.write32(0x80004004, 0x800030E8);
        mem.write32(0x80004008, 0x800030F0);
    }
    Memory mem;
    PpcContext ctx;
};

}  // namespace

TEST_F(LiftedSample, RecursiveCallsPreserveTheGuestStack) {
    ctx.r[3] = 20;
    fn_80003040(ctx, mem);  // fib
    EXPECT_EQ(ctx.r[3], 6765u);
    EXPECT_EQ(ctx.r[1], 0x80400000u);
}

TEST_F(LiftedSample, CountedLoopWithCtr) {
    for (uint32_t i = 0; i < 5; ++i) mem.write32(0x80100000 + 4 * i, (i + 1) * 10);
    ctx.r[3] = 0x80100000;
    ctx.r[4] = 5;
    fn_80003000(ctx, mem);  // sum_words
    EXPECT_EQ(ctx.r[3], 150u);
    EXPECT_EQ(ctx.ctr, 0u);
    ctx.r[3] = 0x80100000;
    ctx.r[4] = 0;
    fn_80003000(ctx, mem);
    EXPECT_EQ(ctx.r[3], 0u);
}

TEST_F(LiftedSample, PairedSinglesDequantizeScaleAndStore) {
    ctx.gqr[2] = (8u << 24) | (5u << 16);  // load u16 scaled by 2^-8
    ctx.gqr[0] = 0;                        // store raw floats
    mem.write16(0x80100100, 512);
    mem.write16(0x80100102, 1024);
    ctx.r[3] = 0x80100100;
    ctx.r[4] = 0x80100200;
    ctx.f[1].ps0 = 1.5;
    fn_800030A0(ctx, mem);  // scale_pairs
    EXPECT_EQ(mem.read_f32(0x80100200), 3.0f);
    EXPECT_EQ(mem.read_f32(0x80100204), 6.0f);
}

TEST_F(LiftedSample, JumpTableSwitch) {
    const uint32_t expected[] = {100, 200, 300, 0xFFFFFFFF, 0xFFFFFFFF};
    for (uint32_t input = 0; input < 5; ++input) {
        ctx.r[3] = input;
        fn_800030C0(ctx, mem);  // select
        EXPECT_EQ(ctx.r[3], expected[input]) << input;
    }
}

TEST_F(LiftedSample, IndirectCallsGoThroughTheDispatchTable) {
    ctx.r[3] = 0x80003040;  // &fib
    ctx.r[4] = 12;
    fn_80003100(ctx, mem);  // call_through
    EXPECT_EQ(ctx.r[3], 144u);
    EXPECT_EQ(ctx.r[1], 0x80400000u);

    ctx.r[3] = 0x80003044;  // not a function entry
    EXPECT_THROW(fn_80003100(ctx, mem), GuestFault);
}

TEST_F(LiftedSample, FloatToIntegerAndCarryChains) {
    ctx.f[1].ps0 = -3.75;
    fn_80003140(ctx, mem);  // truncate
    EXPECT_EQ(ctx.r[3], static_cast<uint32_t>(-3));

    ctx.r[3] = 0x00000001, ctx.r[4] = 0xFFFFFFFF;  // 0x1_FFFFFFFF
    ctx.r[5] = 0x00000000, ctx.r[6] = 0x00000001;  // + 1
    fn_80003160(ctx, mem);                         // add64
    EXPECT_EQ(ctx.r[3], 2u);
    EXPECT_EQ(ctx.r[4], 0u);
}

TEST_F(LiftedSample, HooksThatBranchBackIntoTheirCallerKeepLr) {
    ctx.lr = 0x80005000;  // hook_caller's own return address
    ctx.r[3] = 0x55;
    fn_80003180(ctx, mem);  // hook_caller
    EXPECT_EQ(ctx.r[4], 7u);     // the hook ran
    EXPECT_EQ(ctx.r[3], 0x55u);  // and skipped the instruction after the call
    // A plain `b` preserves LR: at the resume point it still holds the call's return address.
    EXPECT_EQ(ctx.r[5], 0x80003190u);
    EXPECT_EQ(ctx.lr, 0x80005000u);
    EXPECT_EQ(ctx.branch_return, 0u);
    EXPECT_EQ(ctx.r[1], 0x80400000u);
}

TEST_F(LiftedSample, HooksThatResumeTheirCallerThroughCtrKeepLr) {
    ctx.lr = 0x80005000;  // ctr_hook_caller's own return address
    ctx.r[3] = 0x55;
    fn_800031E0(ctx, mem);  // ctr_hook_caller: lis/ori/mtctr/bctrl ctr_hook
    EXPECT_EQ(ctx.r[4], 9u);     // the hook ran
    EXPECT_EQ(ctx.r[3], 0x55u);  // and skipped the two instructions after the call
    // At the resume point LR still holds the call's return address, CTR the computed target.
    EXPECT_EQ(ctx.r[5], 0x800031FCu);
    EXPECT_EQ(ctx.r[6], 0x80003204u);
    EXPECT_EQ(ctx.lr, 0x80005000u);
    EXPECT_EQ(ctx.branch_return, 0u);
    EXPECT_EQ(ctx.r[1], 0x80400000u);
}
