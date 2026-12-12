#include "redshell/fpu.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>

#include "redshell/memory.h"

namespace redshell {
namespace {

constexpr uint64_t kSignBit = uint64_t{1} << 63;
constexpr uint64_t kMantissaMask = (uint64_t{1} << 52) - 1;
constexpr uint64_t kQuietBit = uint64_t{1} << 51;
constexpr uint64_t kDefaultNaN = 0x7FF8000000000000;
// Value placed in the upper word of an FPR by fctiw/mffs.
constexpr uint64_t kIntegerResultHigh = 0xFFF8000000000000;

// Broadway's estimate tables. The values were measured on hardware and published
// by the Dolphin project (Source/Core/Common/FloatUtils.cpp), whose hwtests suite
// (cputest/reciprocal.cpp) checks every input with a zero low word against a real
// console. Only the measured data is used here.
struct EstimateSegment {
    uint32_t base;  // estimate fraction at the start of the segment
    uint32_t step;  // decrease per unit of the interpolation fraction
};

// frsqrte: entries 0-15 cover inputs with an odd exponent and 16-31 an even one,
// each indexed by the top 4 fraction bits and interpolated over the next 11. The
// estimate is the top 26 fraction bits of the result.
constexpr std::array<EstimateSegment, 32> kRsqrtSegments = {{
    {0x1A7E800, 0x568}, {0x17CB800, 0x4F3}, {0x1552800, 0x48D}, {0x130C000, 0x435}, {0x10F2000, 0x3E7},
    {0x0EFF000, 0x3A2}, {0x0D2E000, 0x365}, {0x0B7C000, 0x32E}, {0x09E5000, 0x2FC}, {0x0867000, 0x2D0},
    {0x06FF000, 0x2A8}, {0x05AB800, 0x283}, {0x046A000, 0x261}, {0x0339800, 0x243}, {0x0218800, 0x226},
    {0x0105800, 0x20B}, {0x3FFA000, 0x7A4}, {0x3C29000, 0x700}, {0x38AA000, 0x670}, {0x3572000, 0x5F2},
    {0x3279000, 0x584}, {0x2FB7000, 0x524}, {0x2D26000, 0x4CC}, {0x2AC0000, 0x47E}, {0x2881000, 0x43A},
    {0x2665000, 0x3FA}, {0x2468000, 0x3C2}, {0x2287000, 0x38E}, {0x20C1000, 0x35E}, {0x1F12000, 0x332},
    {0x1D79000, 0x30A}, {0x1BF4000, 0x2E6},
}};

// fres: indexed by the top 5 fraction bits and interpolated over the next 10 with a
// half step rounded down. The estimate is the 23-bit single-precision fraction.
constexpr std::array<EstimateSegment, 32> kRecipSegments = {{
    {0x7FF800, 0x3E1}, {0x783800, 0x3A7}, {0x70EA00, 0x371}, {0x6A0800, 0x340}, {0x638800, 0x313}, {0x5D6200, 0x2EA},
    {0x579000, 0x2C4}, {0x520800, 0x2A0}, {0x4CC800, 0x27F}, {0x47CA00, 0x261}, {0x430800, 0x245}, {0x3E8000, 0x22A},
    {0x3A2C00, 0x212}, {0x360800, 0x1FB}, {0x321400, 0x1E5}, {0x2E4A00, 0x1D1}, {0x2AA800, 0x1BE}, {0x272C00, 0x1AC},
    {0x23D600, 0x19B}, {0x209E00, 0x18B}, {0x1D8800, 0x17C}, {0x1A9000, 0x16E}, {0x17AE00, 0x15B}, {0x14F800, 0x15B},
    {0x124400, 0x143}, {0x0FBE00, 0x143}, {0x0D3800, 0x12D}, {0x0ADE00, 0x12D}, {0x088400, 0x11A}, {0x065000, 0x11A},
    {0x041C00, 0x108}, {0x020C00, 0x106},
}};

struct Unpacked {
    int exponent;       // unbiased
    uint64_t mantissa;  // 52 fraction bits of a normalized value
};

Unpacked unpack_finite_nonzero(uint64_t bits) {
    int exponent = static_cast<int>((bits >> 52) & 0x7FF);
    uint64_t mantissa = bits & kMantissaMask;
    if (exponent == 0) {  // denormal: normalize
        const int shift = std::countl_zero(mantissa) - 11;
        mantissa = (mantissa << shift) & kMantissaMask;
        exponent = 1 - shift;
    }
    return {exponent - 1023, mantissa};
}

double quiet(uint64_t bits) { return std::bit_cast<double>(bits | kQuietBit); }

}  // namespace

uint32_t quant_size(QuantType type) {
    switch (type) {
        case QuantType::U8:
        case QuantType::S8:
            return 1;
        case QuantType::U16:
        case QuantType::S16:
            return 2;
        default:
            return 4;
    }
}

namespace {

// value * 2^exponent. Within the normal float exponents (which hold every GQR scale, -32
// to 32) a multiply by a built 2^exponent rounds exactly like ldexp without the library
// call: games run psq_l and psq_st over whole images (THP movies). ldexp handles the rest.
float scale_by_power_of_two(float value, int exponent) {
    if (exponent < -126 || exponent > 127) return std::ldexp(value, exponent);
    return value * std::bit_cast<float>(static_cast<uint32_t>(exponent + 127) << 23);
}

}  // namespace

float dequantize(uint32_t raw, QuantType type, int scale) {
    float value;
    switch (type) {
        case QuantType::U8:
            value = static_cast<float>(static_cast<uint8_t>(raw));
            break;
        case QuantType::U16:
            value = static_cast<float>(static_cast<uint16_t>(raw));
            break;
        case QuantType::S8:
            value = static_cast<float>(static_cast<int8_t>(raw));
            break;
        case QuantType::S16:
            value = static_cast<float>(static_cast<int16_t>(raw));
            break;
        default:
            return std::bit_cast<float>(raw);
    }
    // INT_MIN cannot be negated; one more makes no difference this far out of range.
    return scale_by_power_of_two(value, -std::max(scale, -std::numeric_limits<int>::max()));
}

uint32_t quantize(float value, QuantType type, int scale) {
    if (quant_size(type) == 4) return std::bit_cast<uint32_t>(value);
    const float scaled = scale_by_power_of_two(value, scale);
    // The bounds are whole numbers, so saturating first and then truncating toward zero
    // (the conversion) gives the same result.
    const auto saturate = [scaled](float lo, float hi) {
        return std::isnan(scaled) ? 0 : static_cast<int32_t>(std::clamp(scaled, lo, hi));
    };
    switch (type) {
        case QuantType::U8:
            return static_cast<uint32_t>(saturate(0, 255));
        case QuantType::U16:
            return static_cast<uint32_t>(saturate(0, 65535));
        case QuantType::S8:
            return static_cast<uint8_t>(static_cast<int8_t>(saturate(-128, 127)));
        case QuantType::S16:
            return static_cast<uint16_t>(static_cast<int16_t>(saturate(-32768, 32767)));
        default:
            return 0;
    }
}

namespace {

uint32_t read_raw(const Memory& mem, uint32_t ea, uint32_t size) {
    switch (size) {
        case 1:
            return mem.read8(ea);
        case 2:
            return mem.read16(ea);
        default:
            return mem.read32(ea);
    }
}

void write_raw(Memory& mem, uint32_t ea, uint32_t size, uint32_t raw) {
    switch (size) {
        case 1:
            mem.write8(ea, raw);
            break;
        case 2:
            mem.write16(ea, raw);
            break;
        default:
            mem.write32(ea, raw);
            break;
    }
}

// psq_st converts like stfs except that values below the single normal range
// flush to a signed zero instead of being denormalized.
float psq_store_single(double value) {
    const uint64_t bits = std::bit_cast<uint64_t>(value);
    const uint32_t biased_exponent = static_cast<uint32_t>((bits >> 52) & 0x7FF);
    if (biased_exponent <= 896 && (bits & ~kSignBit) != 0)
        return std::bit_cast<float>(uint32_t(bits >> 32) & 0x80000000u);
    return std::bit_cast<float>(single_store_bits(value));
}

}  // namespace

void psq_load(PpcContext& ctx, Memory& mem, uint32_t ea, uint32_t frd, bool w, uint32_t gqr_index) {
    const uint32_t gqr = ctx.gqr[gqr_index];
    const QuantType type = gqr_load_type(gqr);
    const int scale = gqr_load_scale(gqr);
    const uint32_t size = quant_size(type);
    const double ps0 = dequantize(read_raw(mem, ea, size), type, scale);
    const double ps1 = w ? 1.0 : dequantize(read_raw(mem, ea + size, size), type, scale);
    ctx.f[frd].set_pair(ps0, ps1);
}

void psq_store(PpcContext& ctx, Memory& mem, uint32_t ea, uint32_t frs, bool w, uint32_t gqr_index) {
    const uint32_t gqr = ctx.gqr[gqr_index];
    const QuantType type = gqr_store_type(gqr);
    const int scale = gqr_store_scale(gqr);
    const uint32_t size = quant_size(type);
    write_raw(mem, ea, size, quantize(psq_store_single(ctx.f[frs].ps0), type, scale));
    if (!w) write_raw(mem, ea + size, size, quantize(psq_store_single(ctx.f[frs].ps1), type, scale));
}

double frsqrte(double value) {
    const uint64_t bits = std::bit_cast<uint64_t>(value);
    const uint64_t magnitude = bits & ~kSignBit;
    if (magnitude == 0) return std::copysign(std::numeric_limits<double>::infinity(), value);
    if (magnitude > 0x7FF0000000000000) return quiet(bits);  // NaN
    if (bits & kSignBit) return std::bit_cast<double>(kDefaultNaN);
    if (magnitude == 0x7FF0000000000000) return 0.0;

    const Unpacked x = unpack_finite_nonzero(bits);
    const EstimateSegment& segment = kRsqrtSegments[(x.exponent & 1 ? 0 : 16) + (x.mantissa >> 48)];
    const uint64_t fraction = segment.base - segment.step * ((x.mantissa >> 37) & 0x7FF);
    // 1/sqrt(m * 2^e) = 1/sqrt(m * 2^(e & 1)) * 2^-(e >> 1). The first factor lies in
    // (1/2, 1] and is encoded as 1.fraction * 2^-1; the arithmetic shift floors odd
    // negative exponents.
    const uint64_t exponent = static_cast<uint64_t>(1022 - (x.exponent >> 1));
    return std::bit_cast<double>((exponent << 52) | (fraction << 26));
}

double fres(double value) {
    const uint64_t bits = std::bit_cast<uint64_t>(value);
    const uint64_t magnitude = bits & ~kSignBit;
    if (magnitude == 0) return std::copysign(std::numeric_limits<double>::infinity(), value);
    if (magnitude > 0x7FF0000000000000) return quiet(bits);
    if (magnitude == 0x7FF0000000000000) return std::copysign(0.0, value);

    // Beyond the single range the estimate saturates: below 2^-128 (denormals
    // included) to the largest single, from 2^126 up to zero.
    const uint32_t biased_exponent = static_cast<uint32_t>(magnitude >> 52);
    if (biased_exponent < 895) return std::copysign(double{std::numeric_limits<float>::max()}, value);
    if (biased_exponent >= 1149) return std::copysign(0.0, value);

    const uint64_t mantissa = bits & kMantissaMask;
    const EstimateSegment& segment = kRecipSegments[mantissa >> 47];
    const uint64_t fraction = segment.base - (segment.step * ((mantissa >> 37) & 0x3FF) + 1) / 2;
    // The result exponent is -(e + 1) for an input exponent e: 2045 - biased.
    const uint64_t exponent = 2045 - biased_exponent;
    return std::bit_cast<double>((bits & kSignBit) | (exponent << 52) | (fraction << 29));
}

double ps_rsqrte(double value) { return std::bit_cast<float>(single_store_bits(frsqrte(value))); }

uint8_t fcmp(PpcContext& ctx, double a, double b) {
    const uint8_t field = std::isnan(a) || std::isnan(b) ? CR_SO : a < b ? CR_LT : a > b ? CR_GT : CR_EQ;
    ctx.fpscr = (ctx.fpscr & ~0xF000u) | (uint32_t{field} << 12);
    return field;
}

namespace {

uint64_t to_int32_bits(double rounded, bool is_nan) {
    int32_t result;
    if (is_nan || rounded < -2147483648.0) {
        result = std::numeric_limits<int32_t>::min();
    } else if (rounded > 2147483647.0) {
        result = std::numeric_limits<int32_t>::max();
    } else {
        result = static_cast<int32_t>(rounded);
    }
    return kIntegerResultHigh | static_cast<uint32_t>(result);
}

}  // namespace

uint64_t fctiwz(double value) { return to_int32_bits(std::trunc(value), std::isnan(value)); }

uint64_t fctiw(const PpcContext& ctx, double value) {
    double rounded;
    switch (ctx.fpscr & 3) {  // FPSCR[RN]
        case 0:
            rounded = std::nearbyint(value);
            break;
        case 1:
            rounded = std::trunc(value);
            break;
        case 2:
            rounded = std::ceil(value);
            break;
        default:
            rounded = std::floor(value);
            break;
    }
    return to_int32_bits(rounded, std::isnan(value));
}

uint64_t mffs(const PpcContext& ctx) { return kIntegerResultHigh | ctx.fpscr; }

namespace {

constexpr uint32_t kFpscrFex = 0x40000000u;
constexpr uint32_t kFpscrVx = 0x20000000u;
// VXSNAN, VXISI, VXIDI, VXZDZ, VXIMZ, VXVC, VXSOFT, VXSQRT, VXCVI.
constexpr uint32_t kFpscrInvalidBits = 0x01F80700u;
// Exception bits mcrfs resets: FX, OX, UX, ZX, XX and every VX* cause.
constexpr uint32_t kFpscrClearable = 0x9FF80700u;

uint32_t field_mask(uint32_t field) { return 0xF0000000u >> (4 * field); }

// Writes `value` into the bits selected by `mask`. FEX and VX are read-only
// summaries, so they are recomputed instead of taken from the guest.
void write_fpscr(PpcContext& ctx, uint32_t mask, uint32_t value) {
    uint32_t fpscr = ((ctx.fpscr & ~mask) | (value & mask)) & ~(kFpscrFex | kFpscrVx);
    if (fpscr & kFpscrInvalidBits) fpscr |= kFpscrVx;
    // VX, OX, UX, ZX and XX sit exactly 22 bits above their enables VE, OE, UE, ZE and XE.
    if ((fpscr >> 22) & fpscr & 0xF8u) fpscr |= kFpscrFex;
    ctx.fpscr = fpscr;
}

}  // namespace

void mtfsf(PpcContext& ctx, uint32_t fields, uint32_t value) {
    uint32_t mask = 0;
    for (uint32_t i = 0; i < 8; ++i) {
        if (fields & (0x80u >> i)) mask |= field_mask(i);
    }
    write_fpscr(ctx, mask, value);
}

void mtfsfi(PpcContext& ctx, uint32_t field, uint32_t value) {
    write_fpscr(ctx, field_mask(field), (value & 0xF) << (28 - 4 * field));
}

void mtfsb(PpcContext& ctx, uint32_t bit, bool value) {
    const uint32_t mask = 0x80000000u >> bit;
    write_fpscr(ctx, mask, value ? mask : 0);
}

void mcrfs(PpcContext& ctx, uint32_t crf_dest, uint32_t fpscr_field) {
    ctx.cr[crf_dest] = static_cast<uint8_t>((ctx.fpscr >> (28 - 4 * fpscr_field)) & 0xF);
    write_fpscr(ctx, field_mask(fpscr_field) & kFpscrClearable, 0);
}

}  // namespace redshell
