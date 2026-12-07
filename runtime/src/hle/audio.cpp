// Audio without a DSP: AI DMA and DSP mailboxes are inert, and the AX output stage
// is replaced by a timer that runs the registered AX frame callback every audio
// frame (3 ms), which is what drives the sound library's thread on hardware.

#include "hle/abi.h"
#include "hle/kernel.h"
#include "hle/modules.h"
#include "hle/system.h"

namespace redshell::hle {
namespace {

constexpr Ticks kAudioFrame = ticks_from_us(3000);

AudioState& audio() { return System::get().audio(); }

void audio_frame(PpcContext& irq) {
    AudioState& state = audio();
    ++state.frames;
    if (state.ax_callback != 0) call_guest(irq, System::get().memory(), state.ax_callback);
}

// __AXOutInit(mode): the output stage that would boot the DSP task and start AI DMA.
void ax_out_init(PpcContext&, Memory&) {
    AudioState& state = audio();
    if (state.event == 0) {
        Kernel& kernel = Kernel::get();
        state.event = kernel.schedule(kernel.now() + kAudioFrame, &audio_frame, kAudioFrame);
    }
    System::get().milestone("AX output started (virtual audio frames)");
}

void ax_register_callback(PpcContext& ctx, Memory&) { std::swap(audio().ax_callback, ctx.r[3]); }
void ai_register_dma_callback(PpcContext& ctx, Memory&) { std::swap(audio().ai_callback, ctx.r[3]); }
void ai_start_dma(PpcContext&, Memory&) { audio().ai_running = true; }
void dsp_add_task(PpcContext&, Memory&) {}  // returns the task (r3) unchanged
void return_zero(PpcContext& ctx, Memory&) { return_u32(ctx, 0); }
void return_one(PpcContext& ctx, Memory&) { return_u32(ctx, 1); }
void nothing(PpcContext&, Memory&) {}

constexpr HandlerEntry kHandlers[] = {
    {"AIInit", &nothing},
    {"__AIClockInit", &nothing},
    {"AIInitDMA", &nothing},
    {"AIStartDMA", &ai_start_dma},
    {"AIRegisterDMACallback", &ai_register_dma_callback},
    {"AIGetDMABytesLeft", &return_zero},
    {"AIGetDSPSampleRate", &return_one},  // 48 kHz
    {"DSPInit", &nothing},
    {"DSPCheckInit", &return_one},
    {"DSPCheckMailToDSP", &return_zero},
    {"DSPCheckMailFromDSP", &return_zero},
    {"DSPReadMailFromDSP", &return_zero},
    {"DSPSendMailToDSP", &nothing},
    {"DSPAddTask", &dsp_add_task},
    {"DSPAssertTask", &nothing},
    {"__AXOutInit", &ax_out_init},
    {"AXRegisterCallback", &ax_register_callback},
};

}  // namespace

std::span<const HandlerEntry> audio_handlers() { return kHandlers; }

}  // namespace redshell::hle
