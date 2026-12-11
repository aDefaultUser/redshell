#include <gtest/gtest.h>

#include <bit>
#include <cmath>
#include <limits>

#include "redshell/fpu.h"
#include "redshell/memory.h"

using namespace redshell;

namespace {
constexpr uint32_t make_gqr(QuantType load_type, int load_scale, QuantType store_type, int store_scale) {
    return ((static_cast<uint32_t>(load_scale) & 0x3F) << 24) | (static_cast<uint32_t>(load_type) << 16) |
           ((static_cast<uint32_t>(store_scale) & 0x3F) << 8) | static_cast<uint32_t>(store_type);
}
}  // namespace

TEST(PairedSingles, DecodesGqrFields) {
    const uint32_t gqr = make_gqr(QuantType::S16, -1, QuantType::U8, 7);
    EXPECT_EQ(gqr_load_type(gqr), QuantType::S16);
    EXPECT_EQ(gqr_load_scale(gqr), -1);
    EXPECT_EQ(gqr_store_type(gqr), QuantType::U8);
    EXPECT_EQ(gqr_store_scale(gqr), 7);
}

TEST(PairedSingles, DequantizesEveryType) {
    EXPECT_EQ(dequantize(200, QuantType::U8, 0), 200.0f);
    EXPECT_EQ(dequantize(0xFF, QuantType::S8, 0), -1.0f);
    EXPECT_EQ(dequantize(0x8000, QuantType::S16, 0), -32768.0f);
    EXPECT_EQ(dequantize(512, QuantType::U16, 8), 2.0f);
    EXPECT_EQ(dequantize(3, QuantType::U8, -2), 12.0f);                                 // negative scale multiplies
    EXPECT_EQ(dequantize(std::bit_cast<uint32_t>(1.25f), QuantType::Float, 5), 1.25f);  // scale ignored for floats
}

TEST(PairedSingles, QuantizesWithSaturationAndTruncation) {
    EXPECT_EQ(quantize(2.0f, QuantType::U16, 8), 512u);
    EXPECT_EQ(quantize(-1.0f, QuantType::U8, 0), 0u);
    EXPECT_EQ(quantize(300.0f, QuantType::U8, 0), 255u);
    EXPECT_EQ(quantize(-200.0f, QuantType::S8, 0), 0x80u);
    EXPECT_EQ(quantize(1e9f, QuantType::S16, 0), 0x7FFFu);
    EXPECT_EQ(quantize(-1.9f, QuantType::S16, 0), 0xFFFFu);  // truncates toward zero: -1
    EXPECT_EQ(quantize(std::numeric_limits<float>::quiet_NaN(), QuantType::S16, 0), 0u);
    EXPECT_EQ(quantize(std::numeric_limits<float>::infinity(), QuantType::U8, 0), 255u);
    EXPECT_EQ(quantize(-std::numeric_limits<float>::infinity(), QuantType::S8, 0), 0x80u);
    // The extreme 6-bit scales.
    EXPECT_EQ(quantize(65535.0f, QuantType::U16, -32), 0u);
    EXPECT_EQ(quantize(1.0f, QuantType::S16, 31), 0x7FFFu);
    EXPECT_EQ(quantize(1.5f * 0x1p-31f, QuantType::U8, 31), 1u);
    EXPECT_EQ(dequantize(1, QuantType::U8, -32), 0x1p32f);
    EXPECT_EQ(dequantize(3, QuantType::U16, 31), 3 * 0x1p-31f);
    // Scales beyond the float exponent range still saturate or flush (not wrap).
    EXPECT_EQ(quantize(1.0f, QuantType::U8, 129), 255u);
    EXPECT_EQ(quantize(-1.0f, QuantType::S16, 200), 0x8000u);
    EXPECT_EQ(quantize(255.0f, QuantType::U8, -200), 0u);
    EXPECT_EQ(dequantize(1, QuantType::U8, -129), std::numeric_limits<float>::infinity());
    EXPECT_EQ(dequantize(1, QuantType::U8, std::numeric_limits<int>::max()), 0.0f);
    EXPECT_EQ(dequantize(1, QuantType::U8, std::numeric_limits<int>::min()), std::numeric_limits<float>::infinity());
    EXPECT_EQ(quantize(-3.5f, QuantType::Float, 0), std::bit_cast<uint32_t>(-3.5f));
}

TEST(PairedSingles, PsqLoadAndStoreUseGqrs) {
    Memory mem;
    PpcContext ctx;
    ctx.gqr[3] = make_gqr(QuantType::S8, 1, QuantType::U16, 4);
    mem.write8(0x80001000, 0xFE);  // -2
    mem.write8(0x80001001, 0x06);  // 6
    psq_load(ctx, mem, 0x80001000, 5, false, 3);
    EXPECT_EQ(ctx.f[5].ps0, -1.0);
    EXPECT_EQ(ctx.f[5].ps1, 3.0);
    psq_load(ctx, mem, 0x80001001, 6, true, 3);  // W=1: one element, ps1 = 1.0
    EXPECT_EQ(ctx.f[6].ps0, 3.0);
    EXPECT_EQ(ctx.f[6].ps1, 1.0);

    ctx.f[7].set_pair(1.5, 4.0);
    psq_store(ctx, mem, 0x80002000, 7, false, 3);  // u16, *16
    EXPECT_EQ(mem.read16(0x80002000), 24u);
    EXPECT_EQ(mem.read16(0x80002002), 64u);
    psq_store(ctx, mem, 0x80002010, 7, false, 0);  // GQR0 = 0: raw floats
    EXPECT_EQ(mem.read_f32(0x80002010), 1.5f);
    EXPECT_EQ(mem.read_f32(0x80002014), 4.0f);
}

TEST(Estimates, FrsqrteHandlesSpecialCases) {
    const double inf = std::numeric_limits<double>::infinity();
    EXPECT_EQ(frsqrte(0.0), inf);
    EXPECT_EQ(frsqrte(-0.0), -inf);
    EXPECT_EQ(frsqrte(inf), 0.0);
    EXPECT_TRUE(std::isnan(frsqrte(-1.0)));
    EXPECT_TRUE(std::isnan(frsqrte(-inf)));
    EXPECT_TRUE(std::isnan(frsqrte(std::numeric_limits<double>::quiet_NaN())));
    // Signaling NaNs come back quiet with their payload.
    const double snan = std::bit_cast<double>(0x7FF0000000000123ull);
    EXPECT_EQ(std::bit_cast<uint64_t>(frsqrte(snan)), 0x7FF8000000000123ull);
}

TEST(Estimates, FrsqrteIsAccurateToTwelveBitsAndDeterministic) {
    double previous = std::numeric_limits<double>::infinity();
    for (double x = 0x1p-20; x < 0x1p20; x *= 1.0009765625) {
        const double estimate = frsqrte(x);
        const double exact = 1.0 / std::sqrt(x);
        ASSERT_LT(std::fabs(estimate - exact) / exact, 1.0 / 4096) << x;
        ASSERT_LE(estimate, previous) << "estimate must be monotonic at " << x;
        ASSERT_EQ(std::bit_cast<uint64_t>(estimate), std::bit_cast<uint64_t>(frsqrte(x)));
        previous = estimate;
    }
    // Denormal inputs are normalized first.
    const double tiny = std::numeric_limits<double>::denorm_min() * 4096;
    EXPECT_LT(std::fabs(frsqrte(tiny) * std::sqrt(tiny) - 1.0), 1.0 / 4096);
    // Exact powers of four land on segment starts.
    EXPECT_NEAR(frsqrte(4.0), 0.5, 0.5 / 4096);
}

TEST(Estimates, FresIsAccurateAndSinglePrecision) {
    const double inf = std::numeric_limits<double>::infinity();
    EXPECT_EQ(fres(0.0), inf);
    EXPECT_EQ(fres(-0.0), -inf);
    EXPECT_EQ(fres(-inf), -0.0);
    EXPECT_TRUE(std::isnan(fres(std::numeric_limits<double>::quiet_NaN())));
    for (double x = -0x1p20; x < 0x1p20; x = x < 0 ? x * 0.99 : x * 1.01 + 1e-6) {
        if (std::fabs(x) < 0x1p-20) {
            x = 0x1p-20;
        }
        const double estimate = fres(x);
        ASSERT_EQ(estimate, round_single(estimate));
        ASSERT_LT(std::fabs(estimate * x - 1.0), 1.0 / 4096) << x;
    }
}

TEST(FloatingPoint, ConvertsToIntegersWithSaturation) {
    EXPECT_EQ(fctiwz(-3.75) & 0xFFFFFFFF, 0xFFFFFFFDu);
    EXPECT_EQ(fctiwz(3.99) & 0xFFFFFFFF, 3u);
    EXPECT_EQ(fctiwz(1e12) & 0xFFFFFFFF, 0x7FFFFFFFu);
    EXPECT_EQ(fctiwz(-1e12) & 0xFFFFFFFF, 0x80000000u);
    EXPECT_EQ(fctiwz(std::numeric_limits<double>::quiet_NaN()) & 0xFFFFFFFF, 0x80000000u);
    PpcContext ctx;
    EXPECT_EQ(fctiw(ctx, 2.5) & 0xFFFFFFFF, 2u);  // round to nearest even
    ctx.fpscr = 2;                                // round toward +infinity
    EXPECT_EQ(fctiw(ctx, 2.1) & 0xFFFFFFFF, 3u);
    ctx.fpscr = 3;  // round toward -infinity
    EXPECT_EQ(fctiw(ctx, -2.1) & 0xFFFFFFFF, 0xFFFFFFFDu);
}

TEST(FloatingPoint, ComparesAndUpdatesFpscr) {
    PpcContext ctx;
    EXPECT_EQ(fcmp(ctx, 1.0, 2.0), CR_LT);
    EXPECT_EQ(fcmp(ctx, 2.0, 1.0), CR_GT);
    EXPECT_EQ(fcmp(ctx, 0.0, -0.0), CR_EQ);
    EXPECT_EQ((ctx.fpscr >> 12) & 0xF, CR_EQ);
    EXPECT_EQ(fcmp(ctx, std::nan(""), 1.0), CR_SO);  // unordered
    mtfsf(ctx, 0x01, 0x3);                           // set RN through field 7
    EXPECT_EQ(ctx.fpscr & 3, 3u);
    mtfsfi(ctx, 7, 0);
    EXPECT_EQ(ctx.fpscr & 0xF, 0u);
    mtfsb(ctx, 31, true);
    EXPECT_EQ(ctx.fpscr & 1, 1u);
    EXPECT_EQ(mffs(ctx) & 0xFFFFFFFF, ctx.fpscr);
}

TEST(FloatingPoint, McrfsCopiesAndClearsExceptionBits) {
    PpcContext ctx;
    // FX, OX, UX, VXSNAN and OE set; VX and FEX are their summaries.
    ctx.fpscr = 0x80000000u | 0x10000000u | 0x08000000u | 0x01000000u | 0x40u;
    mtfsb(ctx, 31, false);  // recompute the summaries through a normal write
    EXPECT_EQ(ctx.fpscr, 0xF9000040u);
    mcrfs(ctx, 2, 0);  // FX FEX VX OX
    EXPECT_EQ(ctx.cr[2], 0xF);
    // FX and OX are cleared; FEX follows OX, VX stays because VXSNAN is still set.
    EXPECT_EQ(ctx.fpscr, 0x29000040u);
    mcrfs(ctx, 3, 1);  // UX ZX XX VXSNAN
    EXPECT_EQ(ctx.cr[3], 0x9);
    EXPECT_EQ(ctx.fpscr, 0x40u);
    ctx.fpscr = 0x3u;
    mcrfs(ctx, 4, 7);  // RN is not an exception bit and stays put
    EXPECT_EQ(ctx.cr[4], 0x3);
    EXPECT_EQ(ctx.fpscr, 0x3u);
}

TEST(FloatingPoint, FpscrSummaryBitsAreReadOnly) {
    PpcContext ctx;
    mtfsf(ctx, 0x80, 0x60000000u);  // FEX and VX through field 0
    mtfsfi(ctx, 0, 0x6);
    mtfsb(ctx, 1, true);
    mtfsb(ctx, 2, true);
    EXPECT_EQ(ctx.fpscr, 0u);
    mtfsb(ctx, 23, true);  // VXCVI
    EXPECT_EQ(ctx.fpscr, 0x20000100u);
    mtfsb(ctx, 2, false);  // VX cannot be cleared while a VX* bit is set
    EXPECT_EQ(ctx.fpscr, 0x20000100u);
    mtfsb(ctx, 24, true);  // VE enables the invalid-operation exception
    EXPECT_EQ(ctx.fpscr, 0x60000180u);
    mtfsf(ctx, 0xFF, 0);
    EXPECT_EQ(ctx.fpscr, 0u);
}
