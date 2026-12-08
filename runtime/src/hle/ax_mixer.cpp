#include "hle/ax_mixer.h"

#include <algorithm>
#include <cstdint>

namespace redshell::hle {
namespace {

using namespace axpb;

constexpr uint32_t kAuxChannelBytes = kAxFrameSamples * 4;
constexpr int32_t kMaxVolume = 0xFFFF;

int16_t clamp16(int64_t value) { return static_cast<int16_t>(std::clamp<int64_t>(value, INT16_MIN, INT16_MAX)); }
int32_t clamp32(int64_t value) { return static_cast<int32_t>(std::clamp<int64_t>(value, INT32_MIN, INT32_MAX)); }
int16_t read_s16(const Memory& mem, uint32_t address) { return static_cast<int16_t>(mem.read16(address)); }

// The voice's sample stream: decodes its format from main memory, loops at the end
// address or stops there, and keeps the decoder state the PB carries between frames.
class SampleReader {
public:
    SampleReader(Memory& mem, uint32_t pb) : mem_(mem), pb_(pb) {
        format_ = mem.read16(pb + kFormat);
        looping_ = mem.read16(pb + kLoopFlag) != 0;
        stream_ = mem.read16(pb + kType) == 1;
        loop_ = mem.read32(pb + kLoopAddress);
        end_ = mem.read32(pb + kEndAddress);
        current_ = mem.read32(pb + kCurrentAddress);
        for (int i = 0; i < 16; ++i) coefficients_[i] = read_s16(mem, pb + kCoefficients + 2 * i);
        pred_scale_ = static_cast<uint8_t>(mem.read16(pb + kPredScale));
        history1_ = read_s16(mem, pb + kHistory1);
        history2_ = read_s16(mem, pb + kHistory2);
    }

    bool ended() const { return ended_; }

    int16_t next() {
        if (ended_) return 0;
        uint32_t address = current_;
        int16_t sample = 0;
        if (!read(address, sample)) {
            ended_ = true;
            return 0;
        }
        current_ = address + 1;
        if (address >= end_) {
            // The DSP's sample reader returns to the loop address at the end address whether
            // or not the voice loops, so a one-shot voice comes to rest there when it stops.
            // The sound library points one-shots' loop address at a silent buffer and treats
            // a voice whose position is inside it as finished.
            current_ = loop_;
            if (looping_) {
                pred_scale_ = static_cast<uint8_t>(mem_.read16(pb_ + kLoopPredScale));
                // A stream's data runs on across the loop, so its history does too.
                if (!stream_) {
                    history1_ = read_s16(mem_, pb_ + kLoopHistory1);
                    history2_ = read_s16(mem_, pb_ + kLoopHistory2);
                }
            } else {
                ended_ = true;
            }
        }
        return sample;
    }

    void store() const {
        mem_.write32(pb_ + kCurrentAddress, current_);
        mem_.write16(pb_ + kPredScale, pred_scale_);
        mem_.write16(pb_ + kHistory1, static_cast<uint16_t>(history1_));
        mem_.write16(pb_ + kHistory2, static_cast<uint16_t>(history2_));
    }

private:
    // Decodes the sample at `address` (moved past an ADPCM frame header if it is on one).
    bool read(uint32_t& address, int16_t& sample) {
        switch (format_) {
            case kFormatAdpcm: {
                // 8-byte frames: a header byte, then 14 nibbles of samples. Addresses
                // count nibbles, so a header sits at every multiple of 16.
                if ((address & 15) == 0) {
                    if (!Memory::is_mapped(address / 2, 1)) return false;
                    pred_scale_ = mem_.read8(address / 2);
                    address += 2;
                }
                if (!Memory::is_mapped(address / 2, 1)) return false;
                const uint8_t byte = mem_.read8(address / 2);
                sample = decode_adpcm((address & 1) ? byte & 15 : byte >> 4, pred_scale_, coefficients_, history1_,
                                      history2_);
                return true;
            }
            case kFormatPcm16:
                // Byte addresses past 4 GiB would wrap into low memory.
                if (address >= 0x80000000u || !Memory::is_mapped(address * 2, 2)) return false;
                sample = read_s16(mem_, address * 2);
                return true;
            case kFormatPcm8:
                if (!Memory::is_mapped(address, 1)) return false;
                sample = static_cast<int16_t>(static_cast<int8_t>(mem_.read8(address)) * 256);
                return true;
            default: return false;
        }
    }

    Memory& mem_;
    uint32_t pb_;
    uint16_t format_;
    bool looping_, stream_;
    uint32_t loop_, end_, current_;
    int16_t coefficients_[16];
    uint8_t pred_scale_;
    int16_t history1_, history2_;
    bool ended_ = false;
};

// Converts the voice to the output rate: `ratio` input samples per output sample in
// 16.16 fixed point, interpolating over the four newest inputs. With no sample rate
// conversion the voice plays 1:1 whatever its ratio holds.
void resample(Memory& mem, uint32_t pb, SampleReader& reader, int16_t out[kAxFrameSamples]) {
    const uint16_t mode = mem.read16(pb + kSrcSelect);
    const bool convert = mode != 2;
    const uint32_t ratio = convert ? std::min(mem.read32(pb + kRatio), 64u << 16) : 0x10000;
    uint32_t fraction = convert ? mem.read16(pb + kFraction) : 0;
    int16_t last[4];
    for (int i = 0; i < 4; ++i) last[i] = read_s16(mem, pb + kLastSamples + 2 * i);

    for (uint32_t i = 0; i < kAxFrameSamples; ++i) {
        fraction += ratio;
        for (uint32_t pull = fraction >> 16; pull > 0; --pull) {
            last[0] = last[1], last[1] = last[2], last[2] = last[3];
            last[3] = reader.next();
        }
        fraction &= 0xFFFF;
        const float t = static_cast<float>(fraction) / 65536.0f;
        const float p0 = last[0], p1 = last[1], p2 = last[2], p3 = last[3];
        float value;
        if (mode == 2) {
            value = p3;
        } else if (mode == 1) {
            value = p2 + (p3 - p2) * t;
        } else {  // cubic (Catmull-Rom) between the middle two samples
            value = p1 + 0.5f * t * (p2 - p0 + t * (2 * p0 - 5 * p1 + 4 * p2 - p3 + t * (3 * (p1 - p2) + p3 - p0)));
        }
        out[i] = clamp16(static_cast<int32_t>(value < 0 ? value - 0.5f : value + 0.5f));
    }

    mem.write16(pb + kFraction, fraction);
    for (int i = 0; i < 4; ++i) mem.write16(pb + kLastSamples + 2 * i, static_cast<uint16_t>(last[i]));
}

// Adds `samples` at a volume ramping by its delta every sample (0x8000 = 1.0) into
// `bus`, and leaves the PB volume where the ramp ended with the ramp spent.
void mix_into(Memory& mem, uint32_t volume_address, const int16_t samples[kAxFrameSamples], int64_t* bus) {
    int32_t volume = mem.read16(volume_address);
    const int32_t delta = read_s16(mem, volume_address + 2);
    if (volume == 0 && delta == 0) return;
    for (uint32_t i = 0; i < kAxFrameSamples; ++i) {
        bus[i] += (samples[i] * volume) >> 15;
        volume = std::clamp(volume + delta, 0, kMaxVolume);
    }
    mem.write16(volume_address, static_cast<uint32_t>(volume));
    mem.write16(volume_address + 2, 0);
}

}  // namespace

int16_t decode_adpcm(uint8_t nibble, uint8_t pred_scale, const int16_t coefficients[16], int16_t& history1,
                     int16_t& history2) {
    const int32_t signed_nibble = nibble >= 8 ? nibble - 16 : nibble;
    const int predictor = (pred_scale >> 4) & 7;
    const int32_t c1 = coefficients[2 * predictor], c2 = coefficients[2 * predictor + 1];
    // Prediction and the scaled nibble in 1.11 fixed point, rounded back to 16 bits.
    const int64_t value =
        int64_t{signed_nibble * (1 << (pred_scale & 15))} * 2048 + int64_t{c1} * history1 + int64_t{c2} * history2;
    const int16_t sample = clamp16((value + 1024) >> 11);
    history2 = history1;
    history1 = sample;
    return sample;
}

AxFrameResult mix_ax_frame(Memory& mem, const AxFrame& frame, std::span<int16_t, 2 * kAxFrameSamples> out) {
    // Main L, R, surround; aux A/B/C L, R, surround.
    // 64-bit accumulators: no voice count or aux return can overflow them.
    int64_t main[3][kAxFrameSamples] = {};
    int64_t aux[3][3][kAxFrameSamples] = {};
    AxFrameResult result;

    for (uint32_t v = 0; v < frame.voices; ++v) {
        const uint32_t pb = frame.pbs + v * kSize;
        if (!Memory::is_mapped(pb, kSize) || mem.read16(pb + kState) != 1) continue;
        ++result.active_voices;

        SampleReader reader(mem, pb);
        int16_t samples[kAxFrameSamples];
        resample(mem, pb, reader, samples);
        reader.store();
        if (reader.ended()) {
            mem.write16(pb + kState, 0);
            ++result.ended_voices;
        }

        if (mem.read16(pb + kLowPass) != 0) {  // one-pole low-pass: y = a0 * x + b0 * y[-1]
            int64_t history = read_s16(mem, pb + kLowPass + 2);
            const int64_t a0 = mem.read16(pb + kLowPass + 4), b0 = mem.read16(pb + kLowPass + 6);
            for (int16_t& sample : samples) {
                history = clamp16((a0 * sample + b0 * history) >> 15);
                sample = static_cast<int16_t>(history);
            }
            mem.write16(pb + kLowPass + 2, static_cast<uint32_t>(history));
        }

        int32_t volume = mem.read16(pb + kVolume);
        const int32_t delta = read_s16(mem, pb + kVolume + 2);
        for (int16_t& sample : samples) {
            sample = clamp16((int64_t{sample} * volume) >> 15);  // the envelope can exceed 1.0
            volume = std::clamp(volume + delta, 0, kMaxVolume);
        }
        mem.write16(pb + kVolume, static_cast<uint32_t>(volume));

        // Mix sends in PB order: L, R, then each aux bus's L and R; the surround sends follow.
        for (int channel = 0; channel < 2; ++channel) {
            mix_into(mem, pb + kMix + 4 * channel, samples, main[channel]);
            for (int bus = 0; bus < 3; ++bus) {
                if (frame.aux[bus].send == 0) continue;
                mix_into(mem, pb + kMix + 8 + 8 * bus + 4 * channel, samples, aux[bus][channel]);
            }
        }
        mix_into(mem, pb + kMix + 32, samples, main[2]);
        for (int bus = 0; bus < 3; ++bus) {
            if (frame.aux[bus].send != 0) mix_into(mem, pb + kMix + 36 + 4 * bus, samples, aux[bus][2]);
        }
    }

    // The aux callbacks get this frame's sends; last frame's results mix back in.
    for (int bus = 0; bus < 3; ++bus) {
        const AxBus& b = frame.aux[bus];
        if (b.send == 0) continue;
        for (uint32_t channel = 0; channel < 3; ++channel) {
            const uint32_t send = b.send + channel * kAuxChannelBytes, ret = b.ret + channel * kAuxChannelBytes;
            const bool returned = b.ret != 0 && Memory::is_mapped(ret, kAuxChannelBytes);
            const bool sendable = Memory::is_mapped(send, kAuxChannelBytes);
            for (uint32_t i = 0; i < kAxFrameSamples; ++i) {
                if (returned) {
                    const int64_t value = static_cast<int32_t>(mem.read32(ret + 4 * i));
                    main[channel][i] += (value * b.return_volume) >> 15;
                }
                if (sendable) mem.write32(send + 4 * i, static_cast<uint32_t>(clamp32(aux[bus][channel][i])));
            }
        }
    }

    // Stereo output: the surround bus folds into both sides at half level.
    for (uint32_t i = 0; i < kAxFrameSamples; ++i) {
        out[2 * i] = clamp16(main[0][i] + main[2][i] / 2);
        out[2 * i + 1] = clamp16(main[1][i] + main[2][i] / 2);
    }
    return result;
}

uint32_t ax_output_buffer(const Memory& mem, uint32_t command_list) {
    // An output command (AX emits opcode 11 or 12 depending on its output mode) is the
    // opcode, a flags word, the surround buffer and the stereo buffer (each a halfword
    // pair). The list then ends, or sends the Wii Remote speakers' audio first: opcode 13
    // and four buffer addresses. The scan checks the whole tail so command arguments do
    // not pass for one.
    constexpr uint16_t kOutputA = 11, kOutputB = 12, kRemoteOutput = 13, kEnd = 14;
    constexpr uint32_t kOutputBytes = 12, kRemoteOutputBytes = 18, kMaxBytes = 4096;
    constexpr uint32_t kBufferBytes = 4 * kAxFrameSamples;
    if (command_list == 0) return 0;
    for (uint32_t at = command_list; at - command_list < kMaxBytes; at += 2) {
        if (!Memory::is_mapped(at, kOutputBytes + 2)) return 0;
        const uint16_t op = mem.read16(at);
        if (op != kOutputA && op != kOutputB) continue;
        const uint32_t next = at + kOutputBytes;
        const bool ends = mem.read16(next) == kEnd ||
                          (mem.read16(next) == kRemoteOutput && Memory::is_mapped(next, kRemoteOutputBytes + 2) &&
                           mem.read16(next + kRemoteOutputBytes) == kEnd);
        const uint32_t buffer = mem.read32(at + 8);
        if (ends && buffer != 0 && buffer % 32 == 0 && Memory::is_mapped(buffer, kBufferBytes)) return buffer;
    }
    return 0;
}

}  // namespace redshell::hle
