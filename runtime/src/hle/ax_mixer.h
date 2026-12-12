#pragma once

// A software model of the AX audio DSP task. Once per audio frame the DSP walks the
// voice parameter blocks (PBs) the AX library keeps in main memory, decodes and
// resamples every running voice, mixes it into the main and auxiliary buses, and
// writes the playback position and decoder state back into the PB. This does the
// same work on the CPU so the lifted AX and sound library code runs unchanged.

#include <array>
#include <cstdint>
#include <deque>
#include <span>

#include "redshell/memory.h"

namespace redshell::hle {

inline constexpr uint32_t kAxSampleRate = 32000;
inline constexpr uint32_t kAxFrameSamples = 96;  // per channel: one 3 ms frame at 32 kHz
// The Wii Remote speakers' mix: one mono channel per remote at 6 kHz.
inline constexpr uint32_t kAxRemoteChannels = 4;
inline constexpr uint32_t kAxRemoteSampleRate = 6000;
inline constexpr uint32_t kAxRemoteFrameSamples = 18;  // one 3 ms frame at 6 kHz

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
// on, x[n-1], x[n-2], y[n-1], y[n-2], b0, b1, b2, a1, a2 (2.14 fixed point; the feedback
// coefficients carry their sign, so y adds a1 y[n-1] + a2 y[n-2]).
inline constexpr uint32_t kBiquad = 194;
// The Wii Remote speakers' path, which taps the voice before its main filters.
inline constexpr uint32_t kRemote = 214;     // nonzero: the voice also plays on the remotes
inline constexpr uint32_t kRemoteMix = 218;  // per remote: main volume, delta, aux volume, delta
// kRemoteFilterLowPass: laid out like kLowPass; kRemoteFilterBiquad: like kBiquad.
inline constexpr uint32_t kRemoteFilter = 276;
inline constexpr uint16_t kRemoteFilterLowPass = 1;
inline constexpr uint16_t kRemoteFilterBiquad = 2;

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

// With `dpl2` (Dolby Pro Logic II output) the main bus and aux A and B carry four
// channels, L, R, rear L and rear R (aux buffers then hold four channels), and aux C is
// off: a voice's surround send feeds the rear left and its aux C sends the rear right of
// the main bus and aux A and B. Otherwise the buses carry L, R and surround.
struct AxFrame {
    uint32_t pbs = 0;  // PB array
    uint32_t voices = 0;
    std::array<AxBus, 3> aux{};
    uint16_t master_volume = 0x8000;
    bool dpl2 = false;
};

struct AxFrameResult {
    uint32_t active_voices = 0;
    uint32_t ended_voices = 0;  // stopped this frame at the end of their data
};

using AxRemoteFrame = std::array<std::array<int16_t, kAxRemoteFrameSamples>, kAxRemoteChannels>;

// Mixes one frame of every running PB into `out` (interleaved stereo: rear and surround
// channels fold into the front ones at equal power, then the master volume applies) and
// the aux sends, and writes the voices' playback state back to their PBs. With `remote`,
// voices sent to the Wii Remotes also mix into their 6 kHz channels.
AxFrameResult mix_ax_frame(Memory& mem, const AxFrame& frame, std::span<int16_t, 2 * kAxFrameSamples> out,
                           AxRemoteFrame* remote = nullptr);

// What a frame's command list asks the DSP to output. The list ends with the output
// command (opcode 11, or 12 for Pro Logic II): the master volume, the surround buffer
// and the stereo buffer. The Wii Remote output (13), four 6 kHz buffers, comes right
// before it (or, in older lists, right after).
struct AxOutput {
    uint32_t buffer = 0;  // where the stereo mix goes; 0: the list has no output
    uint16_t master_volume = 0x8000;
    bool dpl2 = false;
    std::array<uint32_t, kAxRemoteChannels> remote{};  // 0: no buffer for that remote
};
AxOutput ax_output(const Memory& mem, uint32_t command_list);

// The Wii Remote speaker's 4-bit ADPCM, the format games stream with WPADSendStreamData
// (two samples a byte, high nibble first). Each nibble is a sign and three magnitude bits
// worth 1, 1/2 and 1/4 of the step, plus 1/8; the magnitude then scales the step.
struct RemoteAdpcm {
    int32_t predictor = 0;
    int32_t step = 127;
    int16_t decode(uint8_t nibble);
};

// A Wii Remote speaker as the host plays it: the stream the game sends, decoded and queued
// at 6 kHz, then mixed into the TV output one 3 ms frame at a time. The DSP's remote mix
// reaches the speaker only through this stream, as on the console, so nothing plays twice.
struct RemoteSpeaker {
    bool on = false;       // powered (WPADControlSpeaker on)
    bool playing = false;  // configured to play stream data (WPADControlSpeaker play)
    bool muted = false;
    RemoteAdpcm decoder;
    std::deque<int16_t> queue;  // decoded samples not yet played
    bool primed = false;        // enough queued to ride out the gaps between packets
    int16_t last = 0;           // the latest sample played, where the next frame starts

    // Starts a new stream: the game resets its encoder whenever it starts playing.
    void reset();
    // Decodes stream data the game sent (WPADSendStreamData).
    void receive(std::span<const uint8_t> data);
};

// Adds one frame of every playing, unmuted speaker to `stereo` (interleaved, 32 kHz) at
// the speakers' shared `volume` (0-127), centred.
void mix_remote_speakers(std::span<RemoteSpeaker> speakers, uint32_t volume,
                         std::span<int16_t, 2 * kAxFrameSamples> stereo);

}  // namespace redshell::hle
