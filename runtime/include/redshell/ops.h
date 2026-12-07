#pragma once

// Integer, condition-register and memory helpers used by lifted code.

#include <bit>
#include <cstdint>

#include "redshell/context.h"
#include "redshell/memory.h"

namespace redshell {

inline void set_overflow(PpcContext& ctx, bool overflow) {
    ctx.xer_ov = overflow;
    if (overflow) ctx.xer_so = 1;
}

// a + b + carry_in, recording XER[CA].
inline uint32_t add_carry(PpcContext& ctx, uint32_t a, uint32_t b, uint32_t carry_in) {
    const uint64_t sum = uint64_t{a} + b + carry_in;
    ctx.xer_ca = static_cast<uint8_t>(sum >> 32);
    return static_cast<uint32_t>(sum);
}

// a + b + carry_in, recording XER[OV] and XER[SO] (the "o" forms).
inline uint32_t add_overflow(PpcContext& ctx, uint32_t a, uint32_t b, uint32_t carry_in) {
    const int64_t wide = int64_t{static_cast<int32_t>(a)} + static_cast<int32_t>(b) + carry_in;
    set_overflow(ctx, wide != static_cast<int32_t>(wide));
    return a + b + carry_in;
}

inline uint32_t add_carry_overflow(PpcContext& ctx, uint32_t a, uint32_t b, uint32_t carry_in) {
    add_overflow(ctx, a, b, carry_in);
    return add_carry(ctx, a, b, carry_in);
}

inline uint32_t mulhw(uint32_t a, uint32_t b) {
    return static_cast<uint32_t>((int64_t{static_cast<int32_t>(a)} * static_cast<int32_t>(b)) >> 32);
}
inline uint32_t mulhwu(uint32_t a, uint32_t b) { return static_cast<uint32_t>((uint64_t{a} * b) >> 32); }
inline uint32_t mullw_overflow(PpcContext& ctx, uint32_t a, uint32_t b) {
    const int64_t product = int64_t{static_cast<int32_t>(a)} * static_cast<int32_t>(b);
    set_overflow(ctx, product != static_cast<int32_t>(product));
    return static_cast<uint32_t>(product);
}

// Division results for undefined cases follow the 750CL: x/0 and INT_MIN/-1
// yield -1 for negative dividends and 0 otherwise.
inline bool divw_undefined(uint32_t a, uint32_t b) { return b == 0 || (a == 0x80000000u && b == 0xFFFFFFFFu); }
inline uint32_t divw(uint32_t a, uint32_t b) {
    if (divw_undefined(a, b)) return static_cast<int32_t>(a) < 0 ? 0xFFFFFFFFu : 0;
    return static_cast<uint32_t>(static_cast<int32_t>(a) / static_cast<int32_t>(b));
}
inline uint32_t divwu(uint32_t a, uint32_t b) { return b == 0 ? 0 : a / b; }
inline uint32_t divw_overflow(PpcContext& ctx, uint32_t a, uint32_t b) {
    set_overflow(ctx, divw_undefined(a, b));
    return divw(a, b);
}
inline uint32_t divwu_overflow(PpcContext& ctx, uint32_t a, uint32_t b) {
    set_overflow(ctx, b == 0);
    return divwu(a, b);
}

inline uint8_t cmp_signed(const PpcContext& ctx, uint32_t a, uint32_t b) {
    const auto x = static_cast<int32_t>(a), y = static_cast<int32_t>(b);
    return static_cast<uint8_t>((x < y ? CR_LT : x > y ? CR_GT : CR_EQ) | (ctx.xer_so ? CR_SO : 0));
}
inline uint8_t cmp_unsigned(const PpcContext& ctx, uint32_t a, uint32_t b) {
    return static_cast<uint8_t>((a < b ? CR_LT : a > b ? CR_GT : CR_EQ) | (ctx.xer_so ? CR_SO : 0));
}

inline uint32_t rotl(uint32_t value, uint32_t amount) { return std::rotl(value, static_cast<int>(amount & 31)); }
inline uint32_t slw(uint32_t value, uint32_t amount) { return (amount & 0x20) ? 0 : value << (amount & 31); }
inline uint32_t srw(uint32_t value, uint32_t amount) { return (amount & 0x20) ? 0 : value >> (amount & 31); }

// Arithmetic right shift; CA is set when a negative value loses one bits.
inline uint32_t srawi(PpcContext& ctx, uint32_t value, uint32_t amount) {
    const auto signed_value = static_cast<int32_t>(value);
    if (amount == 0) {
        ctx.xer_ca = 0;
        return value;
    }
    ctx.xer_ca = signed_value < 0 && (value & ((1u << amount) - 1)) != 0;
    return static_cast<uint32_t>(signed_value >> amount);
}
inline uint32_t sraw(PpcContext& ctx, uint32_t value, uint32_t amount) {
    if (amount & 0x20) {
        const bool negative = static_cast<int32_t>(value) < 0;
        ctx.xer_ca = negative;
        return negative ? 0xFFFFFFFFu : 0;
    }
    return srawi(ctx, value, amount & 31);
}

inline uint32_t extsb(uint32_t value) {
    return static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(value)));
}
inline uint32_t extsh(uint32_t value) {
    return static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(value)));
}
inline uint32_t cntlzw(uint32_t value) { return static_cast<uint32_t>(std::countl_zero(value)); }
inline uint32_t bswap16(uint32_t value) { return __builtin_bswap16(static_cast<uint16_t>(value)); }
inline uint32_t bswap32(uint32_t value) { return __builtin_bswap32(value); }

// tw/twi: TO bits are lt, gt, eq, ltu, gtu (from 16 down to 1).
inline bool trap_condition(uint32_t to, uint32_t a, uint32_t b) {
    const auto x = static_cast<int32_t>(a), y = static_cast<int32_t>(b);
    return ((to & 16) && x < y) || ((to & 8) && x > y) || ((to & 4) && a == b) || ((to & 2) && a < b) ||
           ((to & 1) && a > b);
}

inline void mcrxr(PpcContext& ctx, uint32_t field) {
    ctx.cr[field] = static_cast<uint8_t>((ctx.xer_so << 3) | (ctx.xer_ov << 2) | (ctx.xer_ca << 1));
    ctx.xer_so = ctx.xer_ov = ctx.xer_ca = 0;
}

inline void lmw(PpcContext& ctx, const Memory& mem, uint32_t ea, uint32_t first) {
    for (uint32_t reg = first; reg < 32; ++reg, ea += 4) ctx.r[reg] = mem.read32(ea);
}
inline void stmw(const PpcContext& ctx, Memory& mem, uint32_t ea, uint32_t first) {
    for (uint32_t reg = first; reg < 32; ++reg, ea += 4) mem.write32(ea, ctx.r[reg]);
}
void lswi(PpcContext& ctx, const Memory& mem, uint32_t ea, uint32_t first, uint32_t nb);
void stswi(const PpcContext& ctx, Memory& mem, uint32_t ea, uint32_t first, uint32_t nb);
void lswx(PpcContext& ctx, const Memory& mem, uint32_t ea, uint32_t first);
void stswx(const PpcContext& ctx, Memory& mem, uint32_t ea, uint32_t first);

// Single-threaded reservation model for lwarx/stwcx.
inline uint32_t lwarx(PpcContext& ctx, const Memory& mem, uint32_t ea) {
    ctx.reservation_valid = true;
    ctx.reservation_address = ea & ~31u;
    return mem.read32(ea);
}
inline void stwcx(PpcContext& ctx, Memory& mem, uint32_t ea, uint32_t value) {
    const bool success = ctx.reservation_valid && ctx.reservation_address == (ea & ~31u);
    if (success) mem.write32(ea, value);
    ctx.reservation_valid = false;
    ctx.cr[0] = static_cast<uint8_t>((success ? CR_EQ : 0) | (ctx.xer_so ? CR_SO : 0));
}

// dcbz/dcbz_l: zero the 32-byte cache block containing ea.
inline void dcbz(Memory& mem, uint32_t ea) {
    const uint32_t block = ea & ~31u;
    for (uint32_t i = 0; i < 32; i += 8) mem.write64(block + i, 0);
}

}  // namespace redshell
