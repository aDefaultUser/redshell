// The AX DSP model (ax_mixer.cpp) on hand-built parameter blocks in guest memory, and
// the WAV writer that --dump-wav uses.
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <vector>

#include "hle/ax_mixer.h"
#include "redshell/memory.h"
#include "redshell/wav.h"

using namespace redshell;
using namespace redshell::hle;

namespace {

constexpr uint32_t kPbs = 0x80100000;
constexpr uint32_t kData = 0x00200000;  // sample data, at a physical address like AX uses
constexpr uint32_t kAuxSend = 0x80110000;
constexpr uint32_t kAuxReturn = 0x80111000;

class AxMixer : public ::testing::Test {
protected:
    // A running voice reading `format` data from kData at 1:1 with no interpolation,
    // full envelope and full left/right volume.
    uint32_t voice(int index, uint16_t format, uint32_t start, uint32_t end) {
        const uint32_t pb = kPbs + index * axpb::kSize;
        mem.write16(pb + axpb::kState, 1);
        mem.write16(pb + axpb::kSrcSelect, 2);
        mem.write16(pb + axpb::kFormat, format);
        mem.write32(pb + axpb::kCurrentAddress, start);
        mem.write32(pb + axpb::kEndAddress, end);
        mem.write32(pb + axpb::kRatio, 0x10000);
        mem.write16(pb + axpb::kVolume, 0x8000);
        mem.write16(pb + axpb::kMix + 0, 0x8000);  // L
        mem.write16(pb + axpb::kMix + 4, 0x8000);  // R
        frame.voices = std::max<uint32_t>(frame.voices, index + 1);
        return pb;
    }
    void pcm16(uint32_t index, int16_t value) { mem.write16(kData + 2 * index, static_cast<uint16_t>(value)); }
    AxFrameResult mix() { return mix_ax_frame(mem, frame, out); }

    Memory mem;
    AxFrame frame{.pbs = kPbs};
    int16_t out[2 * kAxFrameSamples] = {};
};

}  // namespace

TEST(AxAdpcm, DecodesNibblesWithScaleAndPrediction) {
    int16_t coefficients[16] = {};
    coefficients[2] = 2048;  // predictor 1: 1.0 * history1
    coefficients[3] = -1024;  //              -0.5 * history2
    int16_t h1 = 0, h2 = 0;
    EXPECT_EQ(decode_adpcm(0x3, 0x02, coefficients, h1, h2), 12);  // 3 << 2, predictor 0 is zero
    EXPECT_EQ(decode_adpcm(0xF, 0x00, coefficients, h1, h2), -1);  // nibbles are signed
    EXPECT_EQ(h1, -1);
    EXPECT_EQ(h2, 12);
    EXPECT_EQ(decode_adpcm(0x1, 0x10, coefficients, h1, h2), 1 - 1 - 6);  // 1 + h1 - h2 / 2
    h1 = 30000, h2 = 0;
    EXPECT_EQ(decode_adpcm(0x7, 0x1C, coefficients, h1, h2), 32767);  // clamps
}

TEST(AxAdpcm, ExtremeInputsSaturateWithoutOverflow) {
    int16_t coefficients[16];
    for (int16_t& c : coefficients) c = 32767;
    int16_t h1 = 32767, h2 = 32767;
    EXPECT_EQ(decode_adpcm(0x7, 0x7F, coefficients, h1, h2), 32767);
    for (int16_t& c : coefficients) c = -32768;
    h1 = 32767, h2 = 32767;
    EXPECT_EQ(decode_adpcm(0x8, 0x7F, coefficients, h1, h2), -32768);
    EXPECT_EQ(h1, -32768);
    EXPECT_EQ(h2, 32767);
}

TEST_F(AxMixer, PlaysPcm16AndWritesThePositionBack) {
    for (int i = 0; i < 200; ++i) pcm16(i, static_cast<int16_t>(i * 10));
    const uint32_t pb = voice(0, axpb::kFormatPcm16, kData / 2, kData / 2 + 199);
    mem.write16(pb + axpb::kMix + 4, 0x4000);  // right at half volume
    const AxFrameResult result = mix();
    EXPECT_EQ(result.active_voices, 1u);
    for (uint32_t i = 0; i < kAxFrameSamples; ++i) {
        ASSERT_EQ(out[2 * i], static_cast<int16_t>(i * 10)) << i;
        ASSERT_EQ(out[2 * i + 1], static_cast<int16_t>(i * 5)) << i;
    }
    EXPECT_EQ(mem.read32(pb + axpb::kCurrentAddress), kData / 2 + kAxFrameSamples);
    EXPECT_EQ(mem.read16(pb + axpb::kState), 1);
}

TEST_F(AxMixer, Pcm8SamplesScaleToSixteenBits) {
    mem.write8(kData, 0x40);
    mem.write8(kData + 1, 0xC0);
    voice(0, axpb::kFormatPcm8, kData, kData + 1000);
    mix();
    EXPECT_EQ(out[0], 0x4000);
    EXPECT_EQ(out[2], -0x4000);
}

TEST_F(AxMixer, DecodesAdpcmFramesAndKeepsTheDecoderState) {
    // Frames with header 0x00 (predictor 0, scale 1) and nibbles alternating 1, 2.
    for (uint32_t f = 0; f < 8; ++f) {
        mem.write8(kData + 8 * f, 0x00);
        for (uint32_t b = 1; b < 8; ++b) mem.write8(kData + 8 * f + b, 0x12);
    }
    const uint32_t pb = voice(0, axpb::kFormatAdpcm, kData * 2, kData * 2 + 1000);
    mix();
    EXPECT_EQ(out[0], 1);
    EXPECT_EQ(out[2], 2);
    EXPECT_EQ(out[2 * 14], 1);  // the second frame's first sample, after its header
    // 96 samples are 6 frames and 12 samples in: 6 * 16 + 2 + 12 nibbles.
    EXPECT_EQ(mem.read32(pb + axpb::kCurrentAddress), kData * 2 + 6 * 16 + 14);
    EXPECT_EQ(mem.read16(pb + axpb::kHistory1), 2u);
    EXPECT_EQ(mem.read16(pb + axpb::kHistory2), 1u);
}

TEST_F(AxMixer, LoopsBackAndStopsAtTheEnd) {
    for (int i = 0; i < 10; ++i) pcm16(i, static_cast<int16_t>(100 + i));
    const uint32_t looping = voice(0, axpb::kFormatPcm16, kData / 2, kData / 2 + 9);
    mem.write16(looping + axpb::kLoopFlag, 1);
    mem.write32(looping + axpb::kLoopAddress, kData / 2 + 5);
    AxFrameResult result = mix();
    EXPECT_EQ(out[2 * 9], 109);
    EXPECT_EQ(out[2 * 10], 105);
    EXPECT_EQ(out[2 * 15], 105);
    EXPECT_EQ(mem.read16(looping + axpb::kState), 1);
    EXPECT_EQ(result.ended_voices, 0u);

    mem.write16(looping + axpb::kLoopFlag, 0);
    mem.write32(looping + axpb::kCurrentAddress, kData / 2);
    result = mix();
    EXPECT_EQ(out[2 * 9], 109);
    EXPECT_EQ(out[2 * 10], 0);
    EXPECT_EQ(result.ended_voices, 1u);
    EXPECT_EQ(mem.read16(looping + axpb::kState), 0);
    EXPECT_EQ(mem.read32(looping + axpb::kCurrentAddress), kData / 2 + 5);  // back at the loop address
}

TEST_F(AxMixer, AOneShotVoiceStopsAtItsLoopAddress) {
    // NW4R points a one-shot voice's loop address at a silent buffer and reports the sound
    // finished once the voice's position lies inside it (MKW's final lap fanfare waits on this).
    constexpr uint32_t kSilence = kData + 0x1000;
    for (uint32_t f = 0; f < 2; ++f) {
        mem.write8(kData + 8 * f, 0x00);
        for (uint32_t b = 1; b < 8; ++b) mem.write8(kData + 8 * f + b, 0x11);
    }
    const uint32_t pb = voice(0, axpb::kFormatAdpcm, kData * 2 + 2, kData * 2 + 16 + 15);
    mem.write32(pb + axpb::kLoopAddress, kSilence * 2 + 2);
    const AxFrameResult result = mix();
    EXPECT_EQ(out[2 * 27], 1);  // the last of two frames' 28 samples
    EXPECT_EQ(out[2 * 28], 0);
    EXPECT_EQ(result.ended_voices, 1u);
    EXPECT_EQ(mem.read16(pb + axpb::kState), 0);
    EXPECT_EQ(mem.read32(pb + axpb::kCurrentAddress), kSilence * 2 + 2);
}

TEST_F(AxMixer, TheResamplingRatioSetsThePitch) {
    for (int i = 0; i < 400; ++i) pcm16(i, static_cast<int16_t>(i));
    const uint32_t fast = voice(0, axpb::kFormatPcm16, kData / 2, kData / 2 + 399);
    mem.write16(fast + axpb::kSrcSelect, 1);    // linear interpolation
    mem.write32(fast + axpb::kRatio, 0x20000);  // an octave up: two inputs per output
    mix();
    EXPECT_EQ(mem.read32(fast + axpb::kCurrentAddress), kData / 2 + 2 * kAxFrameSamples);
    EXPECT_EQ(out[2 * 10], 20);  // no fraction left: the older of the two newest inputs

    mem.write32(fast + axpb::kCurrentAddress, kData / 2);
    mem.write32(fast + axpb::kRatio, 0x8000);  // an octave down
    for (int i = 0; i < 4; ++i) mem.write16(fast + axpb::kLastSamples + 2 * i, 0);
    mix();
    EXPECT_EQ(mem.read32(fast + axpb::kCurrentAddress), kData / 2 + kAxFrameSamples / 2);
    EXPECT_EQ(mem.read16(fast + axpb::kFraction), 0u);
    // Linear between the two older inputs: every other output lands halfway.
    EXPECT_EQ(out[2 * 21], 9);
    EXPECT_EQ(out[2 * 22], 10);  // 9.5 rounds up
    EXPECT_EQ(out[2 * 23], 10);
}

TEST_F(AxMixer, NoSampleRateConversionPlaysOneToOne) {
    for (int i = 0; i < 200; ++i) pcm16(i, static_cast<int16_t>(i));
    const uint32_t pb = voice(0, axpb::kFormatPcm16, kData / 2, kData / 2 + 199);
    mem.write32(pb + axpb::kRatio, 0);  // stale: AX leaves the ratio alone for SRC type none
    mem.write16(pb + axpb::kFraction, 0x8000);
    mix();
    EXPECT_EQ(mem.read32(pb + axpb::kCurrentAddress), kData / 2 + kAxFrameSamples);
    EXPECT_EQ(out[2 * 10], 10);
    EXPECT_EQ(mem.read16(pb + axpb::kFraction), 0u);
}

TEST_F(AxMixer, Pcm16AddressesThatWouldWrapAreRejected) {
    for (int i = 0; i < 200; ++i) pcm16(i, 1000);
    // Doubled to a byte address this wraps around to kData.
    const uint32_t pb = voice(0, axpb::kFormatPcm16, 0x80000000u + kData / 2, 0x80000000u + kData / 2 + 199);
    const AxFrameResult result = mix();
    EXPECT_EQ(out[0], 0);
    EXPECT_EQ(result.ended_voices, 1u);
    EXPECT_EQ(mem.read16(pb + axpb::kState), 0);
}

TEST_F(AxMixer, AnEnvelopeAboveUnityClampsInsteadOfWrapping) {
    for (int i = 0; i < 100; ++i) pcm16(i, i % 2 ? -30000 : 30000);
    const uint32_t pb = voice(0, axpb::kFormatPcm16, kData / 2, kData / 2 + 99);
    mem.write16(pb + axpb::kVolume, 0xFFFF);  // almost 2.0
    mix();
    EXPECT_EQ(out[0], 32767);
    EXPECT_EQ(out[2], -32768);
}

TEST_F(AxMixer, ExtremeFilterAndAuxValuesSaturate) {
    for (int i = 0; i < 100; ++i) pcm16(i, 32767);
    const uint32_t pb = voice(0, axpb::kFormatPcm16, kData / 2, kData / 2 + 99);
    mem.write16(pb + axpb::kLowPass, 1);
    mem.write16(pb + axpb::kLowPass + 2, 32767);  // history
    mem.write16(pb + axpb::kLowPass + 4, 0xFFFF);  // a0
    mem.write16(pb + axpb::kLowPass + 6, 0xFFFF);  // b0
    for (uint32_t i = 0; i < kAxFrameSamples; ++i) mem.write32(kAuxReturn + 4 * i, 0x7FFFFFFF);
    frame.aux[0] = {.send = kAuxSend, .ret = kAuxReturn, .return_volume = 0xFFFF};
    mix();
    EXPECT_EQ(mem.read16(pb + axpb::kLowPass + 2), 32767u);
    EXPECT_EQ(out[0], 32767);
    EXPECT_EQ(out[2 * 95 + 1], 32767);
}

TEST_F(AxMixer, TheVolumeEnvelopeRampsAndPersists) {
    for (int i = 0; i < 100; ++i) pcm16(i, 1000);
    const uint32_t pb = voice(0, axpb::kFormatPcm16, kData / 2, kData / 2 + 99);
    mem.write16(pb + axpb::kVolume + 2, static_cast<uint16_t>(-0x100));
    mix();
    EXPECT_EQ(out[0], 1000);
    EXPECT_LT(out[2 * 95], out[2 * 1]);
    EXPECT_EQ(mem.read16(pb + axpb::kVolume), 0x8000 - 96 * 0x100);
    EXPECT_EQ(mem.read16(pb + axpb::kVolume + 2), static_cast<uint16_t>(-0x100));
}

TEST_F(AxMixer, VoicesSumAndTheOutputClamps) {
    for (int i = 0; i < 100; ++i) pcm16(i, 30000);
    voice(0, axpb::kFormatPcm16, kData / 2, kData / 2 + 99);
    voice(1, axpb::kFormatPcm16, kData / 2, kData / 2 + 99);
    const uint32_t stopped = voice(2, axpb::kFormatPcm16, kData / 2, kData / 2 + 99);
    mem.write16(stopped + axpb::kState, 0);
    EXPECT_EQ(mix().active_voices, 2u);
    EXPECT_EQ(out[0], 32767);
    EXPECT_EQ(out[1], 32767);
}

TEST_F(AxMixer, AuxSendsReachTheCallbackBufferAndReturnsMixBack) {
    for (int i = 0; i < 100; ++i) pcm16(i, 1000);
    const uint32_t pb = voice(0, axpb::kFormatPcm16, kData / 2, kData / 2 + 99);
    mem.write16(pb + axpb::kMix + 0, 0);       // no dry left
    mem.write16(pb + axpb::kMix + 8, 0x4000);  // aux A left at half
    for (uint32_t i = 0; i < kAxFrameSamples; ++i) mem.write32(kAuxReturn + 4 * i, 300);  // returned left
    frame.aux[0] = {.send = kAuxSend, .ret = kAuxReturn, .return_volume = 0x4000};
    mix();
    EXPECT_EQ(static_cast<int32_t>(mem.read32(kAuxSend)), 500);
    EXPECT_EQ(static_cast<int32_t>(mem.read32(kAuxSend + 384)), 0);  // nothing sent right
    EXPECT_EQ(out[0], 150);                                          // the return at half volume
    EXPECT_EQ(out[1], 1000);

    frame.aux[0].send = 0;  // no callback: no send, no return
    mem.write32(kAuxSend, 0);
    mem.write32(pb + axpb::kCurrentAddress, kData / 2);
    mix();
    EXPECT_EQ(mem.read32(kAuxSend), 0u);
    EXPECT_EQ(out[0], 0);
}

TEST_F(AxMixer, BiquadDelaysAnImpulseAcrossFrameBoundaries) {
    const auto pb = voice(0, axpb::kFormatPcm16, kData / 2, kData / 2 + 200);
    pcm16(95, 2000);
    const auto filter = pb + axpb::kBiquad;
    mem.write16(filter, 1);
    mem.write16(filter + 12, 0x4000);  // b1 = 1
    mem.write16(filter + 16, 0x2000);  // a1 = 1/2
    mix();
    EXPECT_EQ(out[190], 0);
    EXPECT_EQ(mem.read16(filter + 2), 2000);
    mix();
    EXPECT_EQ(out[0], 2000);
    EXPECT_EQ(out[2], 1000);
    EXPECT_EQ(out[4], 500);
}

TEST_F(AxMixer, MasterGainAppliesAfterTheSurroundDownmix) {
    const auto pb = voice(0, axpb::kFormatPcm16, kData / 2, kData / 2 + 300);
    for (int i = 0; i < 300; ++i) pcm16(i, 16384);
    mem.write16(pb + axpb::kMix + 8 * 4, 0x8000);
    mem.write16(pb + axpb::kMix + 6 * 4, 0x4000);
    frame.master_volume = 0x4000;
    mix();
    EXPECT_EQ(out[0], 13984);
    EXPECT_EQ(out[1], 13984);
    frame.dpl2 = true;
    mix();
    EXPECT_EQ(out[0], 13984);
    EXPECT_EQ(out[1], 11088);
    frame.master_volume = 0;
    mix();
    EXPECT_EQ(out[0], 0);
    EXPECT_EQ(out[1], 0);
}

TEST_F(AxMixer, RemoteSendsUseSeparateChannelsAndFilters) {
    const auto pb = voice(0, axpb::kFormatPcm16, kData / 2, kData / 2 + 100);
    for (int i = 0; i < 100; ++i) pcm16(i, 1000);
    mem.write16(pb + axpb::kRemote, 1);
    mem.write16(pb + axpb::kRemoteMix, 0x8000);
    mem.write16(pb + axpb::kRemoteMix + 3 * 8, 0x4000);
    mem.write16(pb + axpb::kRemoteFilter, axpb::kRemoteFilterLowPass);
    mem.write16(pb + axpb::kRemoteFilter + 4, 0x4000);
    AxRemoteFrame remote{};
    mix_ax_frame(mem, frame, out, &remote);
    EXPECT_EQ(out[0], 1000);
    EXPECT_EQ(remote[0].front(), 500);
    EXPECT_EQ(remote[1].front(), 0);
    EXPECT_EQ(remote[2].back(), 0);
    EXPECT_EQ(remote[3].back(), 250);
}

TEST_F(AxMixer, ProLogicTwoSendsFourChannelAuxBuffersAndSkipsAuxC) {
    constexpr uint32_t kAuxBSend = 0x80112000, kAuxCSend = 0x80114000, kChannel = 4 * kAxFrameSamples;
    for (int i = 0; i < 100; ++i) pcm16(i, 1000);
    const uint32_t pb = voice(0, axpb::kFormatPcm16, kData / 2, kData / 2 + 99);
    mem.write16(pb + axpb::kMix + 9 * 4, 0x8000);   // aux A surround: aux A rear left
    mem.write16(pb + axpb::kMix + 7 * 4, 0x4000);   // aux C right: aux A rear right
    mem.write16(pb + axpb::kMix + 11 * 4, 0x2000);  // aux C surround: aux B rear right
    mem.write16(pb + axpb::kMix + 6 * 4, 0x8000);   // aux C left: main rear right
    frame.dpl2 = true;
    frame.aux[0].send = kAuxSend;
    frame.aux[1].send = kAuxBSend;
    frame.aux[2].send = kAuxCSend;  // stale: Pro Logic II lists have no aux C command
    mix();
    EXPECT_EQ(static_cast<int32_t>(mem.read32(kAuxSend + 2 * kChannel)), 1000);
    EXPECT_EQ(static_cast<int32_t>(mem.read32(kAuxSend + 3 * kChannel)), 500);
    EXPECT_EQ(static_cast<int32_t>(mem.read32(kAuxBSend + 3 * kChannel)), 250);
    for (uint32_t channel = 0; channel < 4; ++channel) EXPECT_EQ(mem.read32(kAuxCSend + channel * kChannel), 0u);
    EXPECT_EQ(out[0], 1000);        // L only
    EXPECT_EQ(out[1], 1000 + 707);  // R plus the rear right at equal power
}

TEST(RemoteSpeakerStream, DecodesHighNibbleFirstAcrossPackets) {
    // Each nibble adds or subtracts (4: step, 2: step/2, 1: step/4) + step/8 from the
    // predictor, then scales the step by its magnitude (x0.9 for 0-3, up to x2.4 for 7).
    const uint8_t stream[] = {0x7F, 0x08, 0x4A, 0x5B};
    const int16_t expected[] = {236, -334, -243, -324, 336, -102, 764, -118};
    RemoteSpeaker speaker;
    speaker.receive(std::span(stream).first(1));  // packets split mid-stream keep their state
    speaker.receive(std::span(stream).subspan(1, 2));
    speaker.receive(std::span(stream).subspan(3));
    ASSERT_EQ(speaker.queue.size(), std::size(expected));
    EXPECT_TRUE(std::equal(std::begin(expected), std::end(expected), speaker.queue.begin()));
    EXPECT_EQ(speaker.decoder.predictor, -118);
    EXPECT_EQ(speaker.decoder.step, 905);

    speaker.reset();  // a new stream decodes from the initial state again
    EXPECT_TRUE(speaker.queue.empty());
    EXPECT_EQ(speaker.decoder.predictor, 0);
    EXPECT_EQ(speaker.decoder.step, 127);
    speaker.receive(std::span(stream).first(1));
    EXPECT_EQ(speaker.queue, (std::deque<int16_t>{236, -334}));
    EXPECT_EQ(speaker.decoder.step, 729);
}

TEST(RemoteSpeakerStream, ClampsTheStepAndThePredictor) {
    RemoteAdpcm small;
    EXPECT_EQ(small.decode(0x0), 15);  // 127 * 0.9 would fall below the minimum step
    EXPECT_EQ(small.step, 127);
    EXPECT_EQ(small.decode(0x0), 30);
    EXPECT_EQ(small.decode(0x8), 15);
    EXPECT_EQ(small.step, 127);

    RemoteAdpcm large;
    const int16_t rising[] = {236, 806, 2172, 5449, 13309, 32159, 32767, 32767};
    for (const int16_t sample : rising) EXPECT_EQ(large.decode(0x7), sample);
    EXPECT_EQ(large.step, 24576);  // 24113 * 2.4 stops at the maximum
    EXPECT_EQ(large.decode(0xF), -13313);
    EXPECT_EQ(large.decode(0xF), -32768);
    EXPECT_EQ(large.step, 24576);
}

TEST(RemoteSpeakerStream, PlaysOnePacketBehindAtThirtyTwoKilohertz) {
    std::array<RemoteSpeaker, kAxRemoteChannels> speakers;
    RemoteSpeaker& speaker = speakers[2];
    speaker.on = speaker.playing = true;
    speakers[1].queue.assign(40, 5000);  // not playing: never heard, never drained
    int16_t stereo[2 * kAxFrameSamples] = {};
    speaker.queue.assign(39, 1000);
    mix_remote_speakers(speakers, 127, stereo);
    EXPECT_EQ(speaker.queue.size(), 39u);  // one packet primes the speaker
    EXPECT_EQ(stereo[0], 0);

    speaker.queue.push_back(1000);
    std::fill(std::begin(stereo), std::end(stereo), int16_t{100});
    mix_remote_speakers(speakers, 127, stereo);
    EXPECT_EQ(speaker.queue.size(), 40u - kAxRemoteFrameSamples);
    EXPECT_EQ(stereo[0], 100);        // ramps up from the silence before the stream
    EXPECT_EQ(stereo[2], 100 + 187);  // 18/96 of the way to the first sample
    EXPECT_EQ(stereo[2 * 6], 1100);   // then holds it, centred
    EXPECT_EQ(stereo[2 * 6 + 1], 1100);
    EXPECT_EQ(speaker.last, 1000);
    EXPECT_EQ(speakers[1].queue.size(), 40u);

    speaker.muted = true;  // muted: the stream still drains
    std::fill(std::begin(stereo), std::end(stereo), int16_t{0});
    mix_remote_speakers(speakers, 127, stereo);
    EXPECT_EQ(speaker.queue.size(), 4u);
    EXPECT_EQ(stereo[2 * 50], 0);

    speaker.muted = false;  // runs dry: plays what is left, then waits for a packet
    mix_remote_speakers(speakers, 64, stereo);
    EXPECT_TRUE(speaker.queue.empty());
    EXPECT_FALSE(speaker.primed);
    EXPECT_EQ(stereo[2 * 6], 1000 * 64 / 127);
    EXPECT_EQ(stereo[2 * 95], 0);
}

TEST(AxCommandList, RoutesTheRemoteBuffersAndMasterVolumeOfAFullList) {
    // A constructed list: two earlier commands with address arguments, the remote output's
    // four buffers, the stereo output with its master volume, END.
    Memory mem;
    constexpr uint32_t kList = 0x80200000, kRemote = 0x80240000;
    const uint16_t list[] = {0x0000, 0x8021, 0x0000, 0x0004, 0x8022, 0x0000, 0x000D, 0x8024, 0x0000, 0x8024, 0x0100,
                             0x8024, 0x0200, 0x8024, 0x0300, 0x000B, 0x5A00, 0x8025, 0x0400, 0x8025, 0x0000, 0x000E};
    for (uint32_t i = 0; i < std::size(list); ++i) mem.write16(kList + 2 * i, list[i]);
    const AxOutput output = ax_output(mem, kList);
    EXPECT_EQ(output.buffer, 0x80250000u);
    EXPECT_EQ(output.master_volume, 0x5A00);
    EXPECT_FALSE(output.dpl2);
    for (uint32_t channel = 0; channel < kAxRemoteChannels; ++channel) {
        EXPECT_EQ(output.remote[channel], kRemote + 0x100 * channel) << channel;
    }
}

TEST(AxCommandList, RemoteOutputBeforeStereoChecksEachBuffer) {
    Memory mem;
    constexpr uint32_t list = 0x80120000;
    mem.write16(list, 13);
    mem.write32(list + 2, 0x80300000);
    mem.write32(list + 6, 0x80300001);
    mem.write32(list + 10, 0x817FFFF0);
    mem.write32(list + 14, 0);
    mem.write16(list + 18, 12);
    mem.write16(list + 20, 0x4321);
    mem.write32(list + 26, 0x802F7EA0);
    mem.write16(list + 30, 14);
    const auto output = ax_output(mem, list);
    EXPECT_TRUE(output.dpl2);
    EXPECT_EQ(output.master_volume, 0x4321);
    EXPECT_EQ(output.remote, (std::array<uint32_t, 4>{0x80300000, 0, 0, 0}));
}

TEST(AxCommandList, TheOutputCommandNamesTheMixBuffer) {
    Memory mem;
    constexpr uint32_t kList = 0x80120000;
    // An earlier command whose arguments contain an output opcode, then the output and END.
    const uint16_t list[] = {0x0002, 0x000B, 0x0000, 0x0001, 0x000B, 0x8000, 0x802F, 0x7A20, 0x802F, 0x7EA0, 0x000E};
    for (uint32_t i = 0; i < std::size(list); ++i) mem.write16(kList + 2 * i, list[i]);
    EXPECT_EQ(ax_output(mem, kList).buffer, 0x802F7EA0u);

    mem.write16(kList + 2 * 4, 0x000C);  // the other output mode's opcode
    EXPECT_EQ(ax_output(mem, kList).buffer, 0x802F7EA0u);

    mem.write16(kList + 2 * 9, 0x7EA8);  // a buffer the DSP could not write is no output
    EXPECT_EQ(ax_output(mem, kList).buffer, 0u);
    mem.write16(kList + 2 * 9, 0x7EA0);
    mem.write16(kList + 2 * 10, 0x0000);  // nor is an output command that does not end the list
    EXPECT_EQ(ax_output(mem, kList).buffer, 0u);
    EXPECT_EQ(ax_output(mem, 0x7FFFFFF0).buffer, 0u);  // unmapped
}

TEST(AxCommandList, TheWiiRemoteOutputMayFollowTheOutputCommand) {
    Memory mem;
    constexpr uint32_t kList = 0x80120000;
    const uint16_t list[] = {0x000B, 0x8000, 0x802F, 0x7A20, 0x802F, 0x7EA0,
                             0x000D, 0x8030, 0x0000, 0x8030, 0x0100, 0x8030, 0x0200, 0x8030, 0x0300, 0x000E};
    for (uint32_t i = 0; i < std::size(list); ++i) mem.write16(kList + 2 * i, list[i]);
    EXPECT_EQ(ax_output(mem, kList).buffer, 0x802F7EA0u);
    EXPECT_EQ(ax_output(mem, kList).remote[3], 0x80300300u);
    mem.write16(kList + 2 * 15, 0x0000);  // the remote output must still end the list
    EXPECT_EQ(ax_output(mem, kList).buffer, 0u);
}

TEST(AxCommandList, ANullListHasNoOutputEvenOverMatchingLowMemory) {
    Memory mem;
    // Physical MEM1 starts at 0, so a null list must not scan it.
    const uint16_t list[] = {0x000B, 0x8000, 0x802F, 0x7A20, 0x802F, 0x7EA0, 0x000E};
    for (uint32_t i = 0; i < std::size(list); ++i) mem.write16(2 * i, list[i]);
    EXPECT_EQ(ax_output(mem, 0x00000000).buffer, 0u);
}

TEST(AxCommandList, ANullBufferDoesNotEndTheScan) {
    Memory mem;
    constexpr uint32_t kList = 0x80120000;
    // An earlier command's arguments look like an output to buffer 0 followed by END.
    const uint16_t list[] = {0x0002, 0x000B, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x000E,
                             0x000B, 0x8000, 0x802F, 0x7A20, 0x802F, 0x7EA0, 0x000E};
    for (uint32_t i = 0; i < std::size(list); ++i) mem.write16(kList + 2 * i, list[i]);
    EXPECT_EQ(ax_output(mem, kList).buffer, 0x802F7EA0u);
}

TEST(WavWriter, WritesAPcmHeaderWithTheFinalSizes) {
    const auto path = std::filesystem::temp_directory_path() / "redshell_test.wav";
    {
        WavWriter wav;
        std::string error;
        ASSERT_TRUE(wav.open(path, 32000, 2, &error)) << error;
        const int16_t samples[] = {1, -1, 0x1234, -0x1234};
        wav.write(samples);
        EXPECT_EQ(wav.frames(), 2u);
        EXPECT_TRUE(wav.close());
    }
    std::ifstream file(path, std::ios::binary);
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)), {});
    file.close();
    std::filesystem::remove(path);
    ASSERT_EQ(bytes.size(), 44u + 8u);
    auto u32 = [&](size_t at) { return bytes[at] | bytes[at + 1] << 8 | bytes[at + 2] << 16 | uint32_t{bytes[at + 3]} << 24; };
    EXPECT_EQ(std::string(bytes.begin(), bytes.begin() + 4), "RIFF");
    EXPECT_EQ(u32(4), 36u + 8u);
    EXPECT_EQ(std::string(bytes.begin() + 8, bytes.begin() + 16), "WAVEfmt ");
    EXPECT_EQ(u32(24), 32000u);
    EXPECT_EQ(u32(28), 32000u * 4);
    EXPECT_EQ(u32(40), 8u);
    EXPECT_EQ(bytes[44], 1);
    EXPECT_EQ(bytes[46], 0xFF);
    EXPECT_EQ(bytes[48], 0x34);
    EXPECT_EQ(bytes[49], 0x12);
}

TEST(WavWriter, RejectsAnEmptyFormat) {
    const auto path = std::filesystem::temp_directory_path() / "redshell_test_empty.wav";
    WavWriter wav;
    std::string error;
    EXPECT_FALSE(wav.open(path, 32000, 0, &error));
    EXPECT_FALSE(error.empty());
    EXPECT_FALSE(wav.open(path, 0, 2, &error));
    EXPECT_FALSE(wav.is_open());
    EXPECT_FALSE(std::filesystem::exists(path));
}
