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

// Fixed-point scale of the estimate tables (result mantissa in Q.kTableBits).
constexpr int kTableBits = 26;

struct Segment {
    int64_t base;  // estimate at the start of the segment, Q.kTableBits
    int64_t step;  // decrease per unit of the interpolation fraction
};

// Builds a 32-segment linear approximation of `f` over the inputs
// [start(i), start(i) + width(i)). Each segment interpolates the chord and is
// lowered by half the chord's maximum error, which centres the error band.
template <typename F, typename Start, typename Width>
std::array<Segment, 32> build_table(F f, Start start, Width width_of_segment, int fraction_bits) {
    std::array<Segment, 32> table{};
    const double scale = std::ldexp(1.0, kTableBits);
    const double steps = std::ldexp(1.0, fraction_bits);
    for (int i = 0; i < 32; ++i) {
        const double lo = start(i), hi = lo + width_of_segment(i);
        const double f_lo = f(lo), f_hi = f(hi);
        double chord_error = 0.0;
        for (int k = 1; k < 64; ++k) {
            const double t = lo + (hi - lo) * k / 64.0;
            const double chord = f_lo + (f_hi - f_lo) * k / 64.0;
            chord_error = std::max(chord_error, chord - f(t));
        }
        table[i].base = std::llround((f_lo - chord_error / 2) * scale);
        table[i].step = std::llround((f_lo - f_hi) * scale / steps);
    }
    return table;
}

// frsqrte: segment index = exponent parity * 16 + top 4 mantissa bits.
// Inputs are normalized to [1, 4): [1, 2) for even exponents, [2, 4) for odd.
const std::array<Segment, 32>& rsqrt_table() {
    static const auto table = build_table([](double x) { return 1.0 / std::sqrt(x); },
                                          [](int i) { return (i < 16 ? 1.0 : 2.0) * (1.0 + (i % 16) / 16.0); },
                                          [](int i) { return (i < 16 ? 1.0 : 2.0) / 16.0; }, 11);
    return table;
}

// fres: segment index = top 5 mantissa bits over [1, 2).
const std::array<Segment, 32>& recip_table() {
    static const auto table = build_table([](double x) { return 1.0 / x; }, [](int i) { return 1.0 + i / 32.0; },
                                          [](int) { return 1.0 / 32.0; }, 10);
    return table;
}

struct Unpacked {
    bool negative;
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
    return {(bits & kSignBit) != 0, exponent - 1023, mantissa};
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
    write_raw(mem, ea, size, quantize(static_cast<float>(ctx.f[frs].ps0), type, scale));
    if (!w) write_raw(mem, ea + size, size, quantize(static_cast<float>(ctx.f[frs].ps1), type, scale));
}

double frsqrte(double value) {
    const uint64_t bits = std::bit_cast<uint64_t>(value);
    const uint64_t magnitude = bits & ~kSignBit;
    if (magnitude == 0) return std::copysign(std::numeric_limits<double>::infinity(), value);
    if (magnitude > 0x7FF0000000000000) return quiet(bits);  // NaN
    if (bits & kSignBit) return std::bit_cast<double>(kDefaultNaN);
    if (magnitude == 0x7FF0000000000000) return 0.0;

    const Unpacked x = unpack_finite_nonzero(bits);
    const int odd = x.exponent & 1;
    const auto& segment = rsqrt_table()[odd * 16 + static_cast<int>(x.mantissa >> 48)];
    const int64_t fraction = static_cast<int64_t>((x.mantissa >> 37) & 0x7FF);
    const int64_t estimate = segment.base - segment.step * fraction;
    // 1/sqrt(m * 2^e) = estimate * 2^-((e - odd) / 2), with m in [1, 4).
    return std::ldexp(static_cast<double>(estimate), -kTableBits - (x.exponent - odd) / 2);
}

double fres(double value) {
    const uint64_t bits = std::bit_cast<uint64_t>(value);
    const uint64_t magnitude = bits & ~kSignBit;
    if (magnitude == 0) return std::copysign(std::numeric_limits<double>::infinity(), value);
    if (magnitude > 0x7FF0000000000000) return quiet(bits);
    if (magnitude == 0x7FF0000000000000) return std::copysign(0.0, value);

    const Unpacked x = unpack_finite_nonzero(bits);
    const auto& segment = recip_table()[static_cast<int>(x.mantissa >> 47)];
    const int64_t fraction = static_cast<int64_t>((x.mantissa >> 37) & 0x3FF);
    const int64_t estimate = segment.base - segment.step * fraction;
    const double magnitude_result = std::ldexp(static_cast<double>(estimate), -kTableBits - x.exponent);
    return round_single(x.negative ? -magnitude_result : magnitude_result);
}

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
