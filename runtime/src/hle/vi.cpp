// Video interface: a virtual display that produces vertical retraces at the TV
// mode's rate. Each retrace is an interrupt-context event that runs the guest's
// pre- and post-retrace callbacks, latches the next frame buffer and wakes
// VIWaitForRetrace callers.

#include "hle/abi.h"
#include "hle/kernel.h"
#include "hle/modules.h"
#include "hle/system.h"

namespace redshell::hle {
namespace {

constexpr uint32_t kTvPal = 1;
const WaitKey kRetraceWaiters = host_wait_key(0x56490001);  // "VI"

ViState& vi() { return System::get().vi(); }

Ticks retrace_interval(uint32_t tv_format) {
    return tv_format == kTvPal ? kTicksPerSecond / 50 : kTicksPerSecond * 1001 / 60000;
}

void retrace(PpcContext& irq) {
    System& system = System::get();
    Memory& mem = system.memory();
    ViState& state = system.vi();
    ++state.retraces;
    if (state.host_retrace) state.host_retrace(state.retraces);
    if (state.pre_callback != 0) call_guest(irq, mem, state.pre_callback, {state.retraces});
    if (state.current_framebuffer != state.next_framebuffer) {
        state.current_framebuffer = state.next_framebuffer;
        ++state.framebuffer_changes;
    }
    Kernel::get().wake_all(kRetraceWaiters);
    if (state.post_callback != 0) call_guest(irq, mem, state.post_callback, {state.retraces});
    if (state.retraces == 1) system.milestone("first VI retrace");
    if (state.stop_after != 0 && state.retraces >= state.stop_after) {
        Kernel::get().stop("completed " + std::to_string(state.retraces) + " VI frames", false);
    }
}

// (Re)starts the periodic retrace at the current TV format's rate.
void start_retraces(ViState& state) {
    Kernel& kernel = Kernel::get();
    kernel.cancel(state.retrace_event);
    state.interval = retrace_interval(state.tv_format);
    state.retrace_event = kernel.schedule(kernel.now() + state.interval, &retrace, state.interval);
}

void vi_init(PpcContext&, Memory&) {
    ViState& state = vi();
    if (state.initialized) return;
    state.initialized = true;
    start_retraces(state);
    System::get().milestone("VIInit (retrace interrupts running)");
}

// VIConfigure(const GXRenderModeObj*): viTVmode = (format << 2) | mode.
void vi_configure(PpcContext& ctx, Memory& mem) {
    if (!valid_guest_ptr(ctx.r[3], 4)) return;
    ViState& state = vi();
    state.tv_format = mem.read32(ctx.r[3]) >> 2;
    // Switching between 50 Hz and 60 Hz changes the retrace rate from the next frame on.
    if (state.initialized && retrace_interval(state.tv_format) != state.interval) start_retraces(state);
    System::get().milestone("VIConfigure");
}

void vi_flush(PpcContext&, Memory&) { ++vi().flushes; }
void vi_set_next_framebuffer(PpcContext& ctx, Memory&) { vi().next_framebuffer = ctx.r[3]; }
void vi_get_next_framebuffer(PpcContext& ctx, Memory&) { return_u32(ctx, vi().next_framebuffer); }
void vi_set_black(PpcContext& ctx, Memory&) { vi().black = ctx.r[3] != 0; }
void vi_get_retrace_count(PpcContext& ctx, Memory&) { return_u32(ctx, vi().retraces); }
void vi_get_tv_format(PpcContext& ctx, Memory&) { return_u32(ctx, vi().tv_format); }

void vi_wait_for_retrace(PpcContext&, Memory&) {
    const uint32_t start = vi().retraces;
    while (vi().retraces == start) Kernel::get().block_current(kRetraceWaiters);
}

void vi_set_pre_retrace_callback(PpcContext& ctx, Memory&) { std::swap(vi().pre_callback, ctx.r[3]); }
void vi_set_post_retrace_callback(PpcContext& ctx, Memory&) { std::swap(vi().post_callback, ctx.r[3]); }

void return_zero(PpcContext& ctx, Memory&) { return_u32(ctx, 0); }
void return_one(PpcContext& ctx, Memory&) { return_u32(ctx, 1); }
void nothing(PpcContext&, Memory&) {}

constexpr HandlerEntry kHandlers[] = {
    {"VIInit", &vi_init},
    {"__VIInit", &nothing},
    {"VIConfigure", &vi_configure},
    {"VIConfigurePan", &nothing},
    {"VIFlush", &vi_flush},
    {"VISetNextFrameBuffer", &vi_set_next_framebuffer},
    {"VIGetNextFrameBuffer", &vi_get_next_framebuffer},
    {"VISetBlack", &vi_set_black},
    {"VIGetRetraceCount", &vi_get_retrace_count},
    {"VIGetTvFormat", &vi_get_tv_format},
    {"VIGetDTVStatus", &return_zero},
    {"VIGetNextField", &return_one},
    {"VIGetCurrentLine", &return_zero},
    {"VIWaitForRetrace", &vi_wait_for_retrace},
    {"VISetPreRetraceCallback", &vi_set_pre_retrace_callback},
    {"VISetPostRetraceCallback", &vi_set_post_retrace_callback},
    {"VISetTimeToDimming", &return_one},
    {"VIResetDimmingCount", &nothing},
    {"VISetTrapFilter", &nothing},
    {"__VISetTrapFilter", &nothing},
    {"VISetRGBModeImm", &nothing},
    {"__VISetRGBModeImm", &nothing},
    {"__VISetRGBOverDrive", &nothing},
    {"__VISetRevolutionModeSimple", &nothing},
    {"__VIResetRFIdle", &nothing},
    {"__VISetYUVSEL", &nothing},
    {"__VISetCGMS", &nothing},
    {"__VISetWSS", &nothing},
    {"__VISetClosedCaption", &nothing},
    {"__VISetMacrovision", &nothing},
    {"__VISetGamma", &nothing},
    {"__VISetGammaImm", &nothing},
    {"__VISetFilter4EURGB60", &nothing},
    {"__VISendI2CData", &return_one},
};

}  // namespace

std::span<const HandlerEntry> vi_handlers() { return kHandlers; }

}  // namespace redshell::hle
