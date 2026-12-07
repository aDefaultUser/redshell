// The audio hardware under the lifted AX library: the AI DMA clock and the DSP.
//
// AX's output stage runs unchanged. AIStartDMA starts a timer that raises the AI DMA
// interrupt every audio frame (96 stereo samples at 32 kHz, 3 ms), whose handler
// syncs the voice parameter blocks, services the aux and frame callbacks and mails
// a command list to the DSP. The DSP model then mixes that frame from the parameter
// blocks (ax_mixer.cpp), hands the samples to the host sink and reports the frame
// done through the AX task's resume callback, as the DSP would.

#include <algorithm>
#include <cstdlib>
#include <string>

#include "hle/abi.h"
#include "hle/ax_mixer.h"
#include "hle/kernel.h"
#include "hle/modules.h"
#include "hle/system.h"

namespace redshell::hle {
namespace {

constexpr Ticks kAudioFrame = ticks_from_us(3000);
static_assert(kAxFrameSamples * 1000000ull / kAxSampleRate == 3000, "an audio frame is 3 ms");

// DSPTaskInfo callbacks, called with the task.
constexpr uint32_t kTaskInitCallback = 40;
constexpr uint32_t kTaskResumeCallback = 44;
// The first word of the mail that announces a command list (the next word).
constexpr uint32_t kCommandListMail = 0xBABE0000;
// AX never runs more voices than this; a larger count is a corrupt reply.
constexpr uint32_t kMaxVoices = 256;

AudioState& audio() { return System::get().audio(); }

// AX functions the DSP model asks for the frame's buffers.
struct AxSymbols {
    uint32_t get_pbs, max_voices;
    uint32_t aux_input[3], aux_output[3], aux_return_volume[3];
};

// Resolved when AI DMA starts; null when the image lacks any of them.
const AxSymbols* g_symbols = nullptr;

const AxSymbols* resolve_ax_symbols() {
    static AxSymbols symbols;
    const System& system = System::get();
    symbols.get_pbs = system.symbol_address("__AXGetPBs");
    symbols.max_voices = system.symbol_address("AXGetMaxVoices");
    bool found = symbols.get_pbs != 0 && symbols.max_voices != 0;
    const char* bus[] = {"A", "B", "C"};
    for (int i = 0; i < 3; ++i) {
        symbols.aux_input[i] = system.symbol_address(std::string("__AXGetAux") + bus[i] + "Input");
        symbols.aux_output[i] = system.symbol_address(std::string("__AXGetAux") + bus[i] + "Output");
        symbols.aux_return_volume[i] = system.symbol_address(std::string("AXGetAux") + bus[i] + "ReturnVolume");
        found = found && symbols.aux_input[i] != 0 && symbols.aux_output[i] != 0 && symbols.aux_return_volume[i] != 0;
    }
    return found ? &symbols : nullptr;
}

// Calls `function(void** out)` with `out` in a frame on the guest stack.
uint32_t call_guest_out(PpcContext& ctx, Memory& mem, uint32_t function) {
    const uint32_t stack = ctx.r[1];
    ctx.r[1] = stack - 16;
    mem.write32(ctx.r[1], stack);  // back chain
    mem.write32(ctx.r[1] + 8, 0);
    call_guest(ctx, mem, function, {ctx.r[1] + 8});
    const uint32_t value = mem.read32(ctx.r[1] + 8);
    ctx.r[1] = stack;
    return value;
}

bool voice_running(Memory& mem, const AxFrame& frame, uint32_t voice) {
    const uint32_t pb = frame.pbs + voice * axpb::kSize;
    return Memory::is_mapped(pb, axpb::kSize) && mem.read16(pb + axpb::kState) == 1;
}

void record(AudioStats& stats, const AxFrameResult& result, std::span<const int16_t> samples) {
    ++stats.mixed_frames;
    stats.voice_frames += result.active_voices;
    stats.max_voices = std::max(stats.max_voices, result.active_voices);
    stats.ended_voices += result.ended_voices;
    for (const int16_t sample : samples) {
        stats.peak = std::max(stats.peak, std::abs(static_cast<int32_t>(sample)));
        stats.sum_squares += static_cast<double>(sample) * sample;
    }
    stats.samples += samples.size();
}

// The DSP side of one frame: mix the submitted command list's voices, then report done.
void run_dsp_frame(PpcContext& ctx, Memory& mem) {
    AudioState& state = audio();
    state.frame_submitted = false;
    if (const AxSymbols* symbols = g_symbols) {
        AxFrame frame;
        frame.pbs = call_guest(ctx, mem, symbols->get_pbs);
        frame.voices = std::min(call_guest(ctx, mem, symbols->max_voices), kMaxVoices);
        if (frame.pbs == 0) frame.voices = 0;
        for (int bus = 0; bus < 3; ++bus) {
            frame.aux[bus].send = call_guest_out(ctx, mem, symbols->aux_input[bus]);
            frame.aux[bus].ret = call_guest_out(ctx, mem, symbols->aux_output[bus]);
            frame.aux[bus].return_volume = static_cast<uint16_t>(call_guest(ctx, mem, symbols->aux_return_volume[bus]));
        }
        // A voice that ended in an earlier frame and runs again was restarted by the game.
        state.running.resize(frame.voices);
        for (uint32_t v = 0; v < frame.voices; ++v) {
            if (!state.running[v] && voice_running(mem, frame, v)) ++state.stats.started_voices;
        }
        int16_t samples[2 * kAxFrameSamples];
        const AxFrameResult result = mix_ax_frame(mem, frame, samples);
        for (uint32_t v = 0; v < frame.voices; ++v) state.running[v] = voice_running(mem, frame, v);
        record(state.stats, result, samples);
        if (state.sink) state.sink(samples);
    } else {
        System::get().log("[audio] AX symbols are missing; the DSP model stays silent\n");
    }
    if (!valid_guest_ptr(state.dsp_task, kTaskResumeCallback + 4)) return;
    const uint32_t resume = mem.read32(state.dsp_task + kTaskResumeCallback);
    if (resume != 0) call_guest(ctx, mem, resume, {state.dsp_task});
}

void audio_frame(PpcContext& irq) {
    AudioState& state = audio();
    Memory& mem = System::get().memory();
    ++state.frames;
    if (state.ai_callback != 0) call_guest(irq, mem, state.ai_callback);
    if (state.frame_submitted && state.dsp_task != 0) run_dsp_frame(irq, mem);
}

void ai_register_dma_callback(PpcContext& ctx, Memory&) { std::swap(audio().ai_callback, ctx.r[3]); }

void ai_start_dma(PpcContext&, Memory&) {
    AudioState& state = audio();
    if (state.event != 0) return;
    g_symbols = resolve_ax_symbols();
    Kernel& kernel = Kernel::get();
    state.event = kernel.schedule(kernel.now() + kAudioFrame, &audio_frame, kAudioFrame);
    System::get().milestone("AI DMA started (32 kHz audio frames)");
}

// DSPAddTask(task): the DSP boots the task at once and calls its init callback.
void dsp_add_task(PpcContext& ctx, Memory& mem) {
    const uint32_t task = ctx.r[3];
    audio().dsp_task = task;
    const uint32_t init = valid_guest_ptr(task, kTaskInitCallback + 4) ? mem.read32(task + kTaskInitCallback) : 0;
    if (init != 0) call_guest(ctx, mem, init, {task});
    return_u32(ctx, task);
}

void dsp_send_mail(PpcContext& ctx, Memory&) {
    AudioState& state = audio();
    const uint32_t mail = ctx.r[3];
    if (state.awaiting_command_list) {
        state.awaiting_command_list = false;
        state.frame_submitted = true;
    } else if ((mail & 0xFFFF0000) == kCommandListMail) {
        state.awaiting_command_list = true;
    }
}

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
    {"AIGetDSPSampleRate", &return_one},
    {"DSPInit", &nothing},
    {"DSPCheckInit", &return_one},
    {"DSPCheckMailToDSP", &return_zero},
    {"DSPCheckMailFromDSP", &return_zero},
    {"DSPReadMailFromDSP", &return_zero},
    {"DSPSendMailToDSP", &dsp_send_mail},
    {"DSPAddTask", &dsp_add_task},
    {"DSPAssertTask", &nothing},
};

}  // namespace

std::span<const HandlerEntry> audio_handlers() { return kHandlers; }

}  // namespace redshell::hle
