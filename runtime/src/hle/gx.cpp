// GX with an infinitely fast, invisible GPU. Command streams written to the
// write-gather pipe land in a scratch page; this module answers the calls that
// wait for or report GPU progress (draw done, draw sync tokens, FIFO status) and
// counts frames and draws so the boot runner can show that rendering happens.

#include "hle/abi.h"
#include "hle/kernel.h"
#include "hle/modules.h"
#include "hle/system.h"

namespace redshell::hle {
namespace {

GxState& gx() { return System::get().gx(); }

void run_original(const char* name, PpcContext& ctx, Memory& mem) {
    if (GuestFunction original = hle::original(name)) original(ctx, mem);
}

// The GPU finishes immediately; the "finish" interrupt runs the draw-done callback.
void signal_draw_done(Memory& mem) {
    ++gx().set_draw_done;
    if (const uint32_t callback = gx().draw_done_callback) {
        Kernel::get().schedule_now([&mem, callback](PpcContext& irq) { call_guest(irq, mem, callback); });
    }
}

void gx_set_draw_done(PpcContext&, Memory& mem) { signal_draw_done(mem); }

void gx_draw_done(PpcContext&, Memory& mem) {
    ++gx().draw_done;
    signal_draw_done(mem);
}

void gx_wait_draw_done(PpcContext&, Memory&) {}

void gx_set_draw_done_callback(PpcContext& ctx, Memory&) { std::swap(gx().draw_done_callback, ctx.r[3]); }

// GXSetDrawSync(u16 token): the token interrupt runs the draw-sync callback(token).
void gx_set_draw_sync(PpcContext& ctx, Memory& mem) {
    const auto token = static_cast<uint16_t>(ctx.r[3]);
    gx().last_token = token;
    ++gx().draw_syncs;
    if (const uint32_t callback = gx().draw_sync_callback) {
        Kernel::get().schedule_now([&mem, callback, token](PpcContext& irq) { call_guest(irq, mem, callback, {token}); });
    }
}

void gx_read_draw_sync(PpcContext& ctx, Memory&) { return_u32(ctx, gx().last_token); }
void gx_set_draw_sync_callback(PpcContext& ctx, Memory&) { std::swap(gx().draw_sync_callback, ctx.r[3]); }
void gx_set_break_pt_callback(PpcContext& ctx, Memory&) { std::swap(gx().breakpoint_callback, ctx.r[3]); }

// GXGetGPStatus(overhi*, underlow*, readIdle*, cmdIdle*, brkpt*): always idle.
void gx_get_gp_status(PpcContext& ctx, Memory& mem) {
    const uint8_t values[] = {0, 0, 1, 1, 0};
    for (int i = 0; i < 5; ++i) {
        if (valid_guest_ptr(ctx.r[3 + i], 1)) mem.write8(ctx.r[3 + i], values[i]);
    }
}

void gx_copy_disp(PpcContext& ctx, Memory& mem) {
    GxState& state = gx();
    if (state.copy_disp++ == 0) {
        state.first_copy_disp_retrace = System::get().vi().retraces;
        System::get().milestone("first GXCopyDisp (frame submitted)");
    }
    run_original("GXCopyDisp", ctx, mem);
}

void gx_copy_tex(PpcContext& ctx, Memory& mem) {
    ++gx().copy_tex;
    run_original("GXCopyTex", ctx, mem);
}

void gx_begin(PpcContext& ctx, Memory& mem) {
    GxState& state = gx();
    ++state.begins;
    if (!state.begin_resolved) {
        state.begin_original = hle::original("GXBegin");
        state.begin_resolved = true;
    }
    if (state.begin_original) state.begin_original(ctx, mem);
}

void gx_call_display_list(PpcContext& ctx, Memory& mem) {
    ++gx().display_lists;
    run_original("GXCallDisplayList", ctx, mem);
}

void gx_init(PpcContext& ctx, Memory& mem) {
    run_original("GXInit", ctx, mem);
    System::get().milestone("GXInit");
}

void nothing(PpcContext&, Memory&) {}

constexpr HandlerEntry kHandlers[] = {
    {"GXInit", &gx_init},
    {"GXSetDrawDone", &gx_set_draw_done},
    {"GXWaitDrawDone", &gx_wait_draw_done},
    {"GXDrawDone", &gx_draw_done},
    {"GXSetDrawDoneCallback", &gx_set_draw_done_callback},
    {"GXSetDrawSync", &gx_set_draw_sync},
    {"GXReadDrawSync", &gx_read_draw_sync},
    {"GXSetDrawSyncCallback", &gx_set_draw_sync_callback},
    {"GXSetBreakPtCallback", &gx_set_break_pt_callback},
    {"GXEnableBreakPt", &nothing},
    {"GXDisableBreakPt", &nothing},
    {"GXGetGPStatus", &gx_get_gp_status},
    {"GXAbortFrame", &nothing},
    {"__GXAbort", &nothing},
    {"GXCopyDisp", &gx_copy_disp},
    {"GXCopyTex", &gx_copy_tex},
    {"GXBegin", &gx_begin},
    {"GXCallDisplayList", &gx_call_display_list},
};

}  // namespace

std::span<const HandlerEntry> gx_handlers() { return kHandlers; }

}  // namespace redshell::hle
