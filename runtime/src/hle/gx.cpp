// GX: the lifted SDK writes real command packets (CP, XF, BP, vertices) through
// the write-gather pipe. When rendering, those bytes are collected and executed by
// the GX command processor (gx/fifo.h) at the hardware synchronization points
// handled here; without it they land in a scratch page as before. In both cases the
// GPU finishes instantly: this module answers the calls that wait for or report GPU
// progress (draw done, draw sync tokens, FIFO status) and counts frames and draws.

#include "gx/fifo.h"
#include "hle/abi.h"
#include "hle/kernel.h"
#include "hle/modules.h"
#include "hle/system.h"

namespace redshell::hle {
namespace {

// Processor interface registers holding the CPU FIFO (display list) base, end and write pointer.
constexpr uint32_t kPiFifoBase = 0xCC00300C;
constexpr uint32_t kPiFifoEnd = 0xCC003010;
constexpr uint32_t kPiFifoWrite = 0xCC003014;
constexpr uint32_t kPiFifoWrapped = 0x20000000;
// A FIFO that stops parsing (corrupt stream) is dropped instead of growing forever.
constexpr size_t kMaxPendingFifo = 64u << 20;

GxState& gx() { return System::get().gx(); }

void run_original(const char* name, PpcContext& ctx, Memory& mem) {
    if (GuestFunction original = hle::original(name)) original(ctx, mem);
}

// Executes every complete command written to the pipe so far.
void drain() {
    GxState& state = gx();
    if (state.processor == nullptr || state.fifo.empty()) return;
    const size_t used = state.processor->run(state.fifo);
    state.fifo.erase(state.fifo.begin(), state.fifo.begin() + static_cast<std::ptrdiff_t>(used));
    if (state.fifo.size() > kMaxPendingFifo) {
        System::get().log("GX FIFO stalled with %zu bytes pending; dropping them", state.fifo.size());
        state.fifo.clear();
    }
}

// The GPU finishes immediately; the "finish" interrupt runs the draw-done callback.
void signal_draw_done(Memory& mem) {
    drain();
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

void gx_wait_draw_done(PpcContext&, Memory&) { drain(); }

void gx_set_draw_done_callback(PpcContext& ctx, Memory&) { std::swap(gx().draw_done_callback, ctx.r[3]); }

// GXSetDrawSync(u16 token): the token interrupt runs the draw-sync callback(token).
void gx_set_draw_sync(PpcContext& ctx, Memory& mem) {
    drain();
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

// The copy itself is the BP 0x52 write the original makes; draining executes it.
void gx_copy_disp(PpcContext& ctx, Memory& mem) {
    GxState& state = gx();
    if (state.copy_disp++ == 0) {
        state.first_copy_disp_retrace = System::get().vi().retraces;
        System::get().milestone("first GXCopyDisp (frame submitted)");
    }
    run_original("GXCopyDisp", ctx, mem);
    drain();
}

void gx_copy_tex(PpcContext& ctx, Memory& mem) {
    ++gx().copy_tex;
    run_original("GXCopyTex", ctx, mem);
    drain();
}

// Every draw starts here, so the previous draw's vertices are complete: execute them.
void gx_begin(PpcContext& ctx, Memory& mem) {
    GxState& state = gx();
    ++state.begins;
    drain();
    if (!state.begin_resolved) {
        state.begin_original = hle::original("GXBegin");
        state.begin_resolved = true;
    }
    if (state.begin_original) state.begin_original(ctx, mem);
}

void gx_call_display_list(PpcContext& ctx, Memory& mem) {
    ++gx().display_lists;
    run_original("GXCallDisplayList", ctx, mem);
    drain();
}

// GXBeginDisplayList(list, size) points the CPU FIFO at the list; from then on the
// pipe's bytes are recorded instead of executed.
void gx_begin_display_list(PpcContext& ctx, Memory& mem) {
    GxState& state = gx();
    drain();
    run_original("GXBeginDisplayList", ctx, mem);
    if (state.processor == nullptr) return;
    state.display_list.clear();
    state.recording = true;
    mem.attach_gather_pipe(&state.display_list);
}

// Stores the commands recorded so far (padded to 32 bytes like the gather pipe's
// bursts) in the guest's list buffer and advances the PI write pointer past them. A
// list that does not fit sets the wrap flag, which GXEndDisplayList reports as overflow.
void commit_display_list(Memory& mem) {
    std::vector<uint8_t>& list = gx().display_list;
    list.resize((list.size() + 31) & ~size_t{31}, 0);
    const uint32_t base = mem.read32(kPiFifoBase) & 0x1FFFFFE0;
    const uint32_t end = mem.read32(kPiFifoEnd) & 0x1FFFFFE0;
    // The FIFO end is the start of the last usable 32-byte burst; a zero-sized buffer
    // puts it below the base.
    const bool fits = end >= base && list.size() <= uint64_t{end} - base + 32;
    if (!fits || !mem.copy_in(base, list)) {
        System::get().log("display list of %zu bytes does not fit its buffer at %08X..%08X", list.size(), base, end);
        mem.write32(kPiFifoWrite, base | kPiFifoWrapped);
        return;
    }
    mem.write32(kPiFifoWrite, base + static_cast<uint32_t>(list.size()));
}

// GXFlush writes the pending state and 32 bytes of padding to the pipe. While a list is
// recorded those belong to it: GXEndDisplayList flushes and then reads the PI write
// pointer, so the list is committed here with its final contents.
void gx_flush(PpcContext& ctx, Memory& mem) {
    run_original("GXFlush", ctx, mem);
    if (gx().recording) commit_display_list(mem);
}

// GXEndDisplayList() -> size: the pipe stays on the list until the original (and the
// flush it makes) has returned.
void gx_end_display_list(PpcContext& ctx, Memory& mem) {
    run_original("GXEndDisplayList", ctx, mem);
    GxState& state = gx();
    if (state.recording) {
        state.recording = false;
        mem.attach_gather_pipe(&state.fifo);
    }
}

void gx_init(PpcContext& ctx, Memory& mem) {
    run_original("GXInit", ctx, mem);
    drain();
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
    {"GXFlush", &gx_flush},
    {"GXBeginDisplayList", &gx_begin_display_list},
    {"GXEndDisplayList", &gx_end_display_list},
};

}  // namespace

std::span<const HandlerEntry> gx_handlers() { return kHandlers; }

}  // namespace redshell::hle
