#pragma once

// A software model of the AX audio DSP task. Once per audio frame the DSP walks the
// voice parameter blocks (PBs) the AX library keeps in main memory, decodes and
// resamples every running voice, mixes it into the main and auxiliary buses, and
// writes the playback position and decoder state back into the PB. This does the
// same work on the CPU so the lifted AX and sound library code runs unchanged.

#include <array>
#include <cstdint>
#include <span>

#include "redshell/memory.h"

namespace redshell::hle {

inline constexpr uint32_t kAxSampleRate = 32000;
inline constexpr uint32_t kAxFrameSamples = 96;  // per channel: one 3 ms frame at 32 kHz

// Offsets into an AX parameter block (AXPB, 320 bytes, big endian).
namespace axpb {
inline constexpr uint32_t kSize = 320;
inline constexpr uint32_t kSrcSelect = 8;  // 0 four-tap, 1 linear, 2 none
inline constexpr uint32_t kState = 16;     // 0 stopped, 1 running
inline constexpr uint32_t kType = 18;      // 1 streams ADPCM history across loops
// 24 halfwords: L, R, aux A L/R, aux B L/R, aux C L/R, then the surround sends,
// each a 0x8000 = 1.0 volume followed by its per-sample delta.
inline constexpr uint32_t kMix = 20;
inline constexpr uint32_t kVolume = 106;  // envelope: volume, per-sample delta
inline constexpr uint32_t kLoopFlag = 110;
inline constexpr uint32_t kFormat = 112;
inline constexpr uint32_t kLoopAddress = 114;
inline constexpr uint32_t kEndAddress = 118;
inline constexpr uint32_t kCurrentAddress = 122;
inline constexpr uint32_t kCoefficients = 126;  // 8 predictor pairs, 1.11 fixed point
inline constexpr uint32_t kPredScale = 160;
inline constexpr uint32_t kHistory1 = 162;
inline constexpr uint32_t kHistory2 = 164;
inline constexpr uint32_t kRatio = 166;  // 16.16 input samples per output sample
inline constexpr uint32_t kFraction = 170;
inline constexpr uint32_t kLastSamples = 172;  // the resampler's four newest inputs
inline constexpr uint32_t kLoopPredScale = 180;
inline constexpr uint32_t kLoopHistory1 = 182;
inline constexpr uint32_t kLoopHistory2 = 184;
inline constexpr uint32_t kLowPass = 186;  // on, history, a0, b0

// Sample formats: addresses count nibbles for ADPCM, samples for PCM.
inline constexpr uint16_t kFormatAdpcm = 0;
inline constexpr uint16_t kFormatPcm16 = 10;
inline constexpr uint16_t kFormatPcm8 = 25;
}  // namespace axpb

// Decodes one DSP-ADPCM nibble with the frame header `pred_scale` (predictor index in
// the high nibble, scale exponent in the low one), updating the two-sample history.
int16_t decode_adpcm(uint8_t nibble, uint8_t pred_scale, const int16_t coefficients[16], int16_t& history1,
                     int16_t& history2);

// Where one frame mixes to. Aux buses use three 96-sample channels of 32-bit samples
// (L, R, surround, 384 bytes apart): `send` receives the voices' sends for the
// game's aux callback, `ret` holds what the callback returned a frame earlier.
struct AxBus {
    uint32_t send = 0;  // 0: the bus has no callback
    uint32_t ret = 0;
    uint16_t return_volume = 0x8000;
};

struct AxFrame {
    uint32_t pbs = 0;  // PB array
    uint32_t voices = 0;
    std::array<AxBus, 3> aux{};
};

struct AxFrameResult {
    uint32_t active_voices = 0;
    uint32_t ended_voices = 0;  // stopped this frame at the end of their data
};

// Mixes one frame of every running PB into `out` (interleaved stereo) and the aux
// sends, and writes the voices' playback state back to their PBs.
AxFrameResult mix_ax_frame(Memory& mem, const AxFrame& frame, std::span<int16_t, 2 * kAxFrameSamples> out);

// The main-memory buffer a frame's command list sends the stereo mix to: the address in
// the output command (opcode 11 or 12) that ends the list, optionally followed by the
// Wii Remote output (13). 0 when the list has none or `command_list` is null.
uint32_t ax_output_buffer(const Memory& mem, uint32_t command_list);

}  // namespace redshell::hle
