#include <gtest/gtest.h>

#include "redshell/ops.h"

using namespace redshell;

TEST(Integer, CarryAndOverflow) {
    PpcContext ctx;
    EXPECT_EQ(add_carry(ctx, 0xFFFFFFFF, 1, 0), 0u);
    EXPECT_EQ(ctx.xer_ca, 1);
    EXPECT_EQ(add_carry(ctx, ~5u, 7, 1), 2u);  // subfc: 7 - 5
    EXPECT_EQ(ctx.xer_ca, 1);
    EXPECT_EQ(add_carry(ctx, ~7u, 5, 1), 0xFFFFFFFEu);  // borrow clears CA
    EXPECT_EQ(ctx.xer_ca, 0);
    EXPECT_EQ(add_overflow(ctx, 0x7FFFFFFF, 1, 0), 0x80000000u);
    EXPECT_EQ(ctx.xer_ov, 1);
    EXPECT_EQ(ctx.xer_so, 1);
    add_overflow(ctx, 1, 1, 0);
    EXPECT_EQ(ctx.xer_ov, 0);
    EXPECT_EQ(ctx.xer_so, 1);  // summary overflow is sticky
}

TEST(Integer, ShiftsAndRotates) {
    PpcContext ctx;
    EXPECT_EQ(srawi(ctx, 0xFFFFFFF1, 4), 0xFFFFFFFFu);
    EXPECT_EQ(ctx.xer_ca, 1);
    EXPECT_EQ(srawi(ctx, 0xFFFFFFF0, 4), 0xFFFFFFFFu);
    EXPECT_EQ(ctx.xer_ca, 0);
    EXPECT_EQ(sraw(ctx, 0x80000000, 40), 0xFFFFFFFFu);
    EXPECT_EQ(ctx.xer_ca, 1);
    EXPECT_EQ(slw(1, 32), 0u);
    EXPECT_EQ(srw(0x80000000, 31), 1u);
    EXPECT_EQ(rotl(0x80000001, 1), 3u);
    EXPECT_EQ(cntlzw(0), 32u);
    EXPECT_EQ(extsb(0x80), 0xFFFFFF80u);
    EXPECT_EQ(extsh(0x7FFF), 0x7FFFu);
}

TEST(Integer, DivisionEdgeCases) {
    EXPECT_EQ(divw(static_cast<uint32_t>(-7), 2), static_cast<uint32_t>(-3));
    EXPECT_EQ(divw(5, 0), 0u);
    EXPECT_EQ(divw(static_cast<uint32_t>(-5), 0), 0xFFFFFFFFu);
    EXPECT_EQ(divw(0x80000000, 0xFFFFFFFF), 0xFFFFFFFFu);
    EXPECT_EQ(divwu(5, 0), 0u);
    EXPECT_EQ(mulhw(0x80000000, 2), 0xFFFFFFFFu);
    EXPECT_EQ(mulhwu(0x80000000, 2), 1u);
}

TEST(ConditionRegister, FieldsBitsAndWords) {
    PpcContext ctx;
    ctx.cr[0] = cmp_signed(ctx, static_cast<uint32_t>(-1), 0);
    EXPECT_EQ(ctx.cr[0], CR_LT);
    ctx.cr[7] = cmp_unsigned(ctx, static_cast<uint32_t>(-1), 0);
    EXPECT_EQ(ctx.cr[7], CR_GT);
    EXPECT_EQ(ctx.cr_word(), 0x80000004u);
    ctx.set_crbit(2, true);  // cr0[EQ]
    EXPECT_TRUE(ctx.crbit(2));
    EXPECT_EQ(ctx.cr[0], CR_LT | CR_EQ);
    ctx.set_cr_word(0x12345678, 0x81);  // fields 0 and 7 only
    EXPECT_EQ(ctx.cr[0], 1);
    EXPECT_EQ(ctx.cr[7], 8);
    ctx.set_xer_word(0xE000007F);
    EXPECT_EQ(ctx.xer_word(), 0xE000007Fu);
    mcrxr(ctx, 3);
    EXPECT_EQ(ctx.cr[3], CR_LT | CR_GT | CR_EQ);
    EXPECT_EQ(ctx.xer_word(), 0x7Fu);
    EXPECT_TRUE(trap_condition(16, static_cast<uint32_t>(-1), 0));
    EXPECT_FALSE(trap_condition(2, static_cast<uint32_t>(-1), 0));
}

TEST(MemoryOps, StringMultipleReservationAndDcbz) {
    Memory mem;
    PpcContext ctx;
    for (uint32_t i = 0; i < 8; ++i) mem.write8(0x80001000 + i, 0x10 + i);
    lswi(ctx, mem, 0x80001000, 30, 7);  // r30, r31 (3 bytes, left-justified)
    EXPECT_EQ(ctx.r[30], 0x10111213u);
    EXPECT_EQ(ctx.r[31], 0x14151600u);
    stswi(ctx, mem, 0x80001100, 30, 6);
    EXPECT_EQ(mem.read32(0x80001100), 0x10111213u);
    EXPECT_EQ(mem.read16(0x80001104), 0x1415u);

    ctx.r[29] = 1, ctx.r[30] = 2, ctx.r[31] = 3;
    stmw(ctx, mem, 0x80002000, 29);
    ctx.r[29] = ctx.r[30] = ctx.r[31] = 0;
    lmw(ctx, mem, 0x80002000, 29);
    EXPECT_EQ(ctx.r[29] + ctx.r[30] + ctx.r[31], 6u);

    stwcx(ctx, mem, 0x80003000, 42);  // no reservation: fails
    EXPECT_EQ(ctx.cr[0] & CR_EQ, 0);
    EXPECT_EQ(lwarx(ctx, mem, 0x80003000), 0u);
    stwcx(ctx, mem, 0x80003000, 42);
    EXPECT_EQ(ctx.cr[0] & CR_EQ, CR_EQ);
    EXPECT_EQ(mem.read32(0x80003000), 42u);

    mem.write32(0x80004020, 0xFFFFFFFF);
    mem.write32(0x8000403C, 0xFFFFFFFF);
    mem.write32(0x80004040, 0xFFFFFFFF);
    dcbz(mem, 0x8000402C);
    EXPECT_EQ(mem.read32(0x80004020), 0u);
    EXPECT_EQ(mem.read32(0x8000403C), 0u);
    EXPECT_EQ(mem.read32(0x80004040), 0xFFFFFFFFu);
}
