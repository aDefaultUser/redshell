#include "redshell/ops.h"

namespace redshell {

// String loads fill registers big-endian, four bytes each, wrapping r31 -> r0.
static void load_string(PpcContext& ctx, const Memory& mem, uint32_t ea, uint32_t reg, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t shift = 24 - 8 * (i % 4);
        if (i % 4 == 0) {
            reg = (reg + (i == 0 ? 0 : 1)) % 32;
            ctx.r[reg] = 0;
        }
        ctx.r[reg] |= uint32_t{mem.read8(ea + i)} << shift;
    }
}

static void store_string(const PpcContext& ctx, Memory& mem, uint32_t ea, uint32_t reg, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        if (i % 4 == 0 && i != 0) reg = (reg + 1) % 32;
        mem.write8(ea + i, ctx.r[reg] >> (24 - 8 * (i % 4)));
    }
}

void lswi(PpcContext& ctx, const Memory& mem, uint32_t ea, uint32_t first, uint32_t nb) {
    load_string(ctx, mem, ea, first, nb == 0 ? 32 : nb);
}

void stswi(const PpcContext& ctx, Memory& mem, uint32_t ea, uint32_t first, uint32_t nb) {
    store_string(ctx, mem, ea, first, nb == 0 ? 32 : nb);
}

void lswx(PpcContext& ctx, const Memory& mem, uint32_t ea, uint32_t first) {
    load_string(ctx, mem, ea, first, ctx.xer_byte_count);
}

void stswx(const PpcContext& ctx, Memory& mem, uint32_t ea, uint32_t first) {
    store_string(ctx, mem, ea, first, ctx.xer_byte_count);
}

}  // namespace redshell
