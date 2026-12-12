#pragma once

// Floating-point and paired-single helpers: GQR quantization, reciprocal
// estimates, conversions, compares and FPSCR access.

#include <bit>
#include <cstdint>

#include "redshell/context.h"

namespace redshell {

class Memory;

// Quantized types selectable in a GQR's LD_TYPE/ST_TYPE fields.
enum class QuantType : uint32_t { Float = 0, U8 = 4, U16 = 5, S8 = 6, S16 = 7 };

// GQR layout: LD_SCALE [29:24], LD_TYPE [18:16], ST_SCALE [13:8], ST_TYPE [2:0].
inline QuantType gqr_load_type(uint32_t gqr) { return static_cast<QuantType>((gqr >> 16) & 7); }
inline QuantType gqr_store_type(uint32_t gqr) { return static_cast<QuantType>(gqr & 7); }
// Scales are 6-bit two's complement exponents.
inline int gqr_load_scale(uint32_t gqr) { return static_cast<int>(((gqr >> 24) & 0x3F) ^ 0x20) - 0x20; }
inline int gqr_store_scale(uint32_t gqr) { return static_cast<int>(((gqr >> 8) & 0x3F) ^ 0x20) - 0x20; }

// Bytes occupied by one element; reserved types 1-3 behave like float.
uint32_t quant_size(QuantType type);
// Converts a raw element (zero-extended) to float: value * 2^-scale.
float dequantize(uint32_t raw, QuantType type, int scale);
// Converts float to a raw element: value * 2^scale, saturated, truncated toward zero.
uint32_t quantize(float value, QuantType type, int scale);

// psq_l / psq_st. `w` selects one element (ps1 = 1.0 on load), `gqr_index` picks GQR0-7.
void psq_load(PpcContext& ctx, Memory& mem, uint32_t ea, uint32_t frd, bool w, uint32_t gqr_index);
void psq_store(PpcContext& ctx, Memory& mem, uint32_t ea, uint32_t frs, bool w, uint32_t gqr_index);

// stfs conversion of an FPR to single-precision bits. Broadway truncates instead of
// rounding: from the single normal range up (and for zero) it keeps the sign, the top
// exponent bit and the next 30 bits, so oversized values, infinities and NaNs keep
// their low exponent and high fraction bits and signaling NaNs stay signaling. Values
// down to 2^-149 are denormalized by shifting; anything smaller takes the same bit
// selection, which the architecture leaves undefined but hardware tests report.
// Source: PowerPC Programming Environments Manual, "Floating-Point Store Instructions".
inline uint32_t single_store_bits(double value) {
    const uint64_t bits = std::bit_cast<uint64_t>(value);
    const uint32_t biased_exponent = static_cast<uint32_t>((bits >> 52) & 0x7FF);
    if (biased_exponent - 874 <= 896 - 874) {
        // Shift 1.fraction right so its exponent reaches -126, keeping 23 bits.
        const uint32_t significand = 0x80000000u | static_cast<uint32_t>((bits >> 21) & 0x7FFFFFFF);
        return (static_cast<uint32_t>(bits >> 32) & 0x80000000u) | (significand >> (905 - biased_exponent));
    }
    return (static_cast<uint32_t>(bits >> 32) & 0xC0000000u) | (static_cast<uint32_t>(bits >> 29) & 0x3FFFFFFFu);
}

// Reciprocal estimates, bit-exact with Broadway: a 32-segment base/step table
// indexed by the top fraction bits (and exponent parity for frsqrte), linear
// interpolation over the next bits, IEEE special cases. fres returns a single.
double frsqrte(double value);
double fres(double value);
// ps_rsqrte: the frsqrte estimate truncated to single precision like stfs.
double ps_rsqrte(double value);

// fcmpu/fcmpo/ps_cmp*: returns the CR field and records FPSCR[FPCC].
uint8_t fcmp(PpcContext& ctx, double a, double b);

// fctiw/fctiwz: raw FPR bits with the 32-bit result in the low word.
uint64_t fctiw(const PpcContext& ctx, double value);
uint64_t fctiwz(double value);

uint64_t mffs(const PpcContext& ctx);
void mtfsf(PpcContext& ctx, uint32_t fields, uint32_t value);
void mtfsfi(PpcContext& ctx, uint32_t field, uint32_t value);
void mtfsb(PpcContext& ctx, uint32_t bit, bool value);
void mcrfs(PpcContext& ctx, uint32_t crf_dest, uint32_t fpscr_field);

}  // namespace redshell
