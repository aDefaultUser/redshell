// The audio hardware under the lifted AX library: the AI DMA clock and the DSP.
//
// AX's output stage runs unchanged. AIStartDMA starts a timer that raises the AI DMA
// interrupt every audio frame (96 stereo samples at 32 kHz, 3 ms), whose handler
// syncs the voice parameter blocks, services the aux and frame callbacks, queues the
// previous frame's mix with AIInitDMA and mails a command list to the DSP. The AI then
// plays the queued block from main memory to the host sink. The DSP model mixes the
// frame from the parameter blocks (ax_mixer.cpp) into the output buffer the command
// list names and reports the frame done through the AX task's resume callback, as the
// DSP would. Going through guest memory matters: the THP movie player takes over the
// AI callback, mixes its own audio into the block AX queued and plays the result.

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
// AI DMA registers AIInitDMA sets: the block's physical start address and its length
// in 32-byte units. Bit 15 of the length register is the DMA enable flag AIStartDMA
// sets. Lifted code such as AIGetDMAStartAddr and AIGetDMAEnableFlag reads them back.
constexpr uint32_t kAiDmaStartHigh = 0xCC005030;
constexpr uint32_t kAiDmaStartLow = 0xCC005032;
constexpr uint32_t kAiDmaLength = 0xCC005036;
constexpr uint32_t kAiDmaEnable = 0x8000;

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

void record_mix(AudioStats& stats, const AxFrameResult& result) {
    ++stats.mixed_frames;
    stats.voice_frames += result.active_voices;
    stats.max_voices = std::max(stats.max_voices, result.active_voices);
    stats.ended_voices += result.ended_voices;
}

void record_output(AudioStats& stats, std::span<const int16_t> samples) {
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
        const AxOutput output = ax_output(mem, state.command_list);
        AxFrame frame;
        frame.master_volume = output.master_volume;
        frame.dpl2 = output.dpl2;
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
        AxRemoteFrame remote{};
        const AxFrameResult result = mix_ax_frame(mem, frame, samples, &remote);
        for (uint32_t v = 0; v < frame.voices; ++v) state.running[v] = voice_running(mem, frame, v);
        record_mix(state.stats, result);
        // The DSP writes big-endian samples; a list without an output command mixes to nowhere.
        for (uint32_t channel = 0; channel < kAxRemoteChannels; ++channel) {
            const uint32_t buffer = output.remote[channel];
            if (buffer == 0) continue;
            for (uint32_t i = 0; i < kAxRemoteFrameSamples; ++i) {
                mem.write16(buffer + 2 * i, static_cast<uint16_t>(remote[channel][i]));
            }
        }
        if (const uint32_t buffer = output.buffer) {
            for (uint32_t i = 0; i < 2 * kAxFrameSamples; ++i) {
                mem.write16(buffer + 2 * i, static_cast<uint16_t>(samples[i]));
            }
        } else if (state.command_list != 0 && !state.reported_missing_output) {
            state.reported_missing_output = true;
            System::get().log("[audio] AX command list %08X has no output buffer; the mix is dropped\n",
                              state.command_list);
        }
    } else {
        System::get().log("[audio] AX symbols are missing; the DSP model stays silent\n");
    }
    if (!valid_guest_ptr(state.dsp_task, kTaskResumeCallback + 4)) return;
    const uint32_t resume = mem.read32(state.dsp_task + kTaskResumeCallback);
    if (resume != 0) call_guest(ctx, mem, resume, {state.dsp_task});
}

// The AI side of one frame: play the block AIInitDMA queued, reading it as the DMA would.
void play_queued_block(const Memory& mem) {
    AudioState& state = audio();
    int16_t samples[2 * kAxFrameSamples] = {};
    const uint32_t start = 0x80000000 | (state.dma_start & 0x1FFFFFE0);
    // One interrupt plays one 3 ms frame; AX always queues exactly that much.
    const uint32_t length = std::min<uint32_t>(state.dma_length, sizeof(samples));
    if (state.dma_length > sizeof(samples) && !state.reported_long_block) {
        state.reported_long_block = true;
        System::get().log("[audio] AI DMA block of %u bytes; only the first %zu play per frame\n",
                          state.dma_length, sizeof(samples));
    }
    if (Memory::is_mapped(start, length)) {
        for (uint32_t i = 0; i < length / 2; ++i) samples[i] = static_cast<int16_t>(mem.read16(start + 2 * i));
    }
    mix_remote_speakers(state.speakers, state.speaker_volume, samples);
    record_output(state.stats, samples);
    if (state.sink) state.sink(samples);
}

void audio_frame(PpcContext& irq) {
    AudioState& state = audio();
    Memory& mem = System::get().memory();
    ++state.frames;
    if (state.ai_callback != 0) call_guest(irq, mem, state.ai_callback);
    play_queued_block(mem);
    if (state.frame_submitted && state.dsp_task != 0) run_dsp_frame(irq, mem);
}

void ai_register_dma_callback(PpcContext& ctx, Memory&) { std::swap(audio().ai_callback, ctx.r[3]); }

// AIInitDMA(start, length): the block the AI plays next.
void ai_init_dma(PpcContext& ctx, Memory& mem) {
    AudioState& state = audio();
    state.dma_start = ctx.r[3];
    // The length register counts 32-byte units in 15 bits; the AI plays what it holds.
    const uint32_t units = (ctx.r[4] >> 5) & 0x7FFF;
    state.dma_length = units << 5;
    mem.write16(kAiDmaStartHigh, (state.dma_start >> 16) & 0x1FFF);
    mem.write16(kAiDmaStartLow, state.dma_start & 0xFFE0);
    mem.write16(kAiDmaLength, (mem.read16(kAiDmaLength) & kAiDmaEnable) | units);
}

void ai_start_dma(PpcContext&, Memory& mem) {
    AudioState& state = audio();
    mem.write16(kAiDmaLength, mem.read16(kAiDmaLength) | kAiDmaEnable);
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
        state.command_list = mail;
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
    {"AIInitDMA", &ai_init_dma},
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
