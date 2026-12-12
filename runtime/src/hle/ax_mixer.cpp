#include "hle/ax_mixer.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>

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
void mix_into(Memory& mem, uint32_t volume_address, std::span<const int16_t> samples, int64_t* bus) {
    int32_t volume = mem.read16(volume_address);
    const int32_t delta = read_s16(mem, volume_address + 2);
    if (volume == 0 && delta == 0) return;
    for (size_t i = 0; i < samples.size(); ++i) {
        bus[i] += (samples[i] * volume) >> 15;
        volume = std::clamp(volume + delta, 0, kMaxVolume);
    }
    mem.write16(volume_address, static_cast<uint32_t>(volume));
    mem.write16(volume_address + 2, 0);
}

// The one-pole low-pass at `at` (see axpb::kLowPass): y = a0 * x + b0 * y[n-1] in 1.15.
void low_pass(Memory& mem, uint32_t at, std::span<int16_t> samples) {
    int64_t history = read_s16(mem, at + 2);
    const int64_t a0 = mem.read16(at + 4), b0 = mem.read16(at + 6);
    for (int16_t& sample : samples) {
        history = clamp16((a0 * sample + b0 * history) >> 15);
        sample = static_cast<int16_t>(history);
    }
    mem.write16(at + 2, static_cast<uint32_t>(history));
}

// The biquad at `at` (see axpb::kBiquad).
void biquad(Memory& mem, uint32_t at, std::span<int16_t> samples) {
    int64_t x1 = read_s16(mem, at + 2), x2 = read_s16(mem, at + 4);
    int64_t y1 = read_s16(mem, at + 6), y2 = read_s16(mem, at + 8);
    const int64_t b0 = read_s16(mem, at + 10), b1 = read_s16(mem, at + 12), b2 = read_s16(mem, at + 14);
    const int64_t a1 = read_s16(mem, at + 16), a2 = read_s16(mem, at + 18);
    for (int16_t& sample : samples) {
        const int16_t y = clamp16((b0 * sample + b1 * x1 + b2 * x2 + a1 * y1 + a2 * y2) >> 14);
        x2 = x1, x1 = sample;
        y2 = y1, y1 = y;
        sample = y;
    }
    mem.write16(at + 2, static_cast<uint16_t>(x1));
    mem.write16(at + 4, static_cast<uint16_t>(x2));
    mem.write16(at + 6, static_cast<uint16_t>(y1));
    mem.write16(at + 8, static_cast<uint16_t>(y2));
}

// The voice's share of the remotes' mix: the frame averaged down to 6 kHz (each remote
// sample covers 16/3 voice samples, so whole groups of 5, 5 and 6 fill the frame),
// through the remote filter, then sent at each remote's main volume. This DSP's command
// list has no bus for the remotes' aux sends, so those are left alone.
void mix_remote(Memory& mem, uint32_t pb, std::span<const int16_t, kAxFrameSamples> voice,
                int64_t (&remote)[kAxRemoteChannels][kAxRemoteFrameSamples]) {
    int16_t samples[kAxRemoteFrameSamples];
    for (uint32_t i = 0; i < kAxRemoteFrameSamples; ++i) {
        const uint32_t begin = i * kAxFrameSamples / kAxRemoteFrameSamples;
        const uint32_t end = (i + 1) * kAxFrameSamples / kAxRemoteFrameSamples;
        int32_t sum = 0;
        for (uint32_t j = begin; j < end; ++j) sum += voice[j];
        samples[i] = static_cast<int16_t>(sum / static_cast<int32_t>(end - begin));
    }
    const uint16_t filter = mem.read16(pb + kRemoteFilter);
    if (filter == kRemoteFilterLowPass) low_pass(mem, pb + kRemoteFilter, samples);
    if (filter == kRemoteFilterBiquad) biquad(mem, pb + kRemoteFilter, samples);
    for (uint32_t channel = 0; channel < kAxRemoteChannels; ++channel) {
        mix_into(mem, pb + kRemoteMix + 8 * channel, samples, remote[channel]);
    }
}

// A PB send: the volume pair at kMix + 4 * field and the channel of the main bus
// (bus -1) or aux bus it feeds. The fields are L, R, aux A L/R, aux B L/R, aux C L/R,
// surround, then aux A/B/C surround.
struct Send {
    uint8_t field;
    int8_t bus;
    uint8_t channel;
};
constexpr Send kSends[] = {{0, -1, 0}, {1, -1, 1}, {2, 0, 0},  {3, 0, 1},  {4, 1, 0},  {5, 1, 1},
                           {6, 2, 0},  {7, 2, 1},  {8, -1, 2}, {9, 0, 2}, {10, 1, 2}, {11, 2, 2}};
// Pro Logic II: the surround sends feed the rear left, the aux C sends the rear right.
constexpr Send kDpl2Sends[] = {{0, -1, 0}, {1, -1, 1}, {2, 0, 0},  {3, 0, 1},  {4, 1, 0},  {5, 1, 1},
                               {6, -1, 3}, {7, 0, 3},  {8, -1, 2}, {9, 0, 2}, {10, 1, 2}, {11, 1, 3}};
constexpr uint32_t kBusChannels = 4;

// The step scale per magnitude in 1/256ths (the guest's encoder table is exact in them).
constexpr int32_t kRemoteStepScale[8] = {230, 230, 230, 230, 307, 409, 512, 614};
constexpr int32_t kRemoteMinStep = 127, kRemoteMaxStep = 24576;
constexpr size_t kSpeakerPrimeSamples = 40;                      // one 20-byte stream packet
constexpr size_t kSpeakerMaxQueue = kAxRemoteSampleRate / 10;  // 100 ms; older samples drop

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

AxFrameResult mix_ax_frame(Memory& mem, const AxFrame& frame, std::span<int16_t, 2 * kAxFrameSamples> out,
                           AxRemoteFrame* remote) {
    // Main and aux A/B/C: L, R, surround (L, R, rear L, rear R with Pro Logic II).
    // 64-bit accumulators: no voice count or aux return can overflow them.
    int64_t main[kBusChannels][kAxFrameSamples] = {};
    int64_t aux[3][kBusChannels][kAxFrameSamples] = {};
    int64_t remotes[kAxRemoteChannels][kAxRemoteFrameSamples] = {};
    const std::span<const Send> sends = frame.dpl2 ? std::span<const Send>(kDpl2Sends) : kSends;
    const uint32_t buses = frame.dpl2 ? 2 : 3, channels = frame.dpl2 ? 4 : 3;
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

        int32_t envelope[kAxFrameSamples];  // can exceed 1.0
        int32_t volume = mem.read16(pb + kVolume);
        const int32_t delta = read_s16(mem, pb + kVolume + 2);
        for (int32_t& gain : envelope) {
            gain = volume;
            volume = std::clamp(volume + delta, 0, kMaxVolume);
        }
        mem.write16(pb + kVolume, static_cast<uint32_t>(volume));

        if (remote != nullptr && mem.read16(pb + kRemote) != 0) {
            int16_t voice[kAxFrameSamples];
            for (uint32_t i = 0; i < kAxFrameSamples; ++i) voice[i] = clamp16((int64_t{samples[i]} * envelope[i]) >> 15);
            mix_remote(mem, pb, voice, remotes);
        }

        if (mem.read16(pb + kLowPass) != 0) low_pass(mem, pb + kLowPass, samples);
        if (mem.read16(pb + kBiquad) != 0) biquad(mem, pb + kBiquad, samples);
        for (uint32_t i = 0; i < kAxFrameSamples; ++i) samples[i] = clamp16((int64_t{samples[i]} * envelope[i]) >> 15);

        for (const Send& send : sends) {
            const uint32_t volume_address = pb + kMix + 4 * send.field;
            if (send.bus < 0) {
                mix_into(mem, volume_address, samples, main[send.channel]);
            } else if (frame.aux[send.bus].send != 0) {
                mix_into(mem, volume_address, samples, aux[send.bus][send.channel]);
            }
        }
    }

    // The aux callbacks get this frame's sends; last frame's results mix back in.
    for (uint32_t bus = 0; bus < buses; ++bus) {
        const AxBus& b = frame.aux[bus];
        if (b.send == 0) continue;
        for (uint32_t channel = 0; channel < channels; ++channel) {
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

    // Stereo output: the surround channel folds into both sides, or each rear channel into
    // its side, at equal power (1/sqrt(2) in 1.15), then the master volume applies.
    constexpr int64_t kFold = 23170;
    for (uint32_t i = 0; i < kAxFrameSamples; ++i) {
        const int64_t rear_left = main[2][i], rear_right = frame.dpl2 ? main[3][i] : main[2][i];
        const int64_t left = main[0][i] + ((rear_left * kFold) >> 15);
        const int64_t right = main[1][i] + ((rear_right * kFold) >> 15);
        out[2 * i] = clamp16((left * frame.master_volume) >> 15);
        out[2 * i + 1] = clamp16((right * frame.master_volume) >> 15);
    }
    if (remote != nullptr) {
        for (uint32_t channel = 0; channel < kAxRemoteChannels; ++channel) {
            for (uint32_t i = 0; i < kAxRemoteFrameSamples; ++i) (*remote)[channel][i] = clamp16(remotes[channel][i]);
        }
    }
    return result;
}

AxOutput ax_output(const Memory& mem, uint32_t command_list) {
    // The output command is the opcode, the master volume, the surround buffer and the
    // stereo buffer (each a halfword pair); the remote output is opcode 13 and four buffer
    // addresses. The scan checks the whole tail so command arguments do not pass for one.
    constexpr uint16_t kStereoOutput = 11, kDpl2Output = 12, kRemoteOutput = 13, kEnd = 14;
    constexpr uint32_t kOutputBytes = 12, kRemoteOutputBytes = 18, kMaxBytes = 4096;
    constexpr uint32_t kBufferBytes = 4 * kAxFrameSamples, kRemoteBufferBytes = 2 * kAxRemoteFrameSamples;
    const auto remote_buffers = [&mem](uint32_t command) {
        std::array<uint32_t, kAxRemoteChannels> buffers{};
        for (uint32_t channel = 0; channel < kAxRemoteChannels; ++channel) {
            const uint32_t buffer = mem.read32(command + 2 + 4 * channel);
            if (buffer != 0 && buffer % 2 == 0 && Memory::is_mapped(buffer, kRemoteBufferBytes)) buffers[channel] = buffer;
        }
        return buffers;
    };
    if (command_list == 0) return {};
    for (uint32_t at = command_list; at - command_list < kMaxBytes; at += 2) {
        if (!Memory::is_mapped(at, kOutputBytes + 2)) return {};
        const uint16_t op = mem.read16(at);
        if (op != kStereoOutput && op != kDpl2Output) continue;
        const uint32_t next = at + kOutputBytes;
        const bool remote_after = mem.read16(next) == kRemoteOutput && Memory::is_mapped(next, kRemoteOutputBytes + 2) &&
                                  mem.read16(next + kRemoteOutputBytes) == kEnd;
        const uint32_t buffer = mem.read32(at + 8);
        if ((mem.read16(next) != kEnd && !remote_after) || buffer == 0 || buffer % 32 != 0 ||
            !Memory::is_mapped(buffer, kBufferBytes)) {
            continue;
        }
        AxOutput output{.buffer = buffer, .master_volume = mem.read16(at + 2), .dpl2 = op == kDpl2Output};
        if (remote_after) {
            output.remote = remote_buffers(next);
        } else if (at - command_list >= kRemoteOutputBytes && mem.read16(at - kRemoteOutputBytes) == kRemoteOutput) {
            output.remote = remote_buffers(at - kRemoteOutputBytes);
        }
        return output;
    }
    return {};
}

int16_t RemoteAdpcm::decode(uint8_t nibble) {
    const int32_t half = step / 2, quarter = half / 2;
    int32_t delta = quarter / 2;
    if (nibble & 4) delta += step;
    if (nibble & 2) delta += half;
    if (nibble & 1) delta += quarter;
    predictor = std::clamp<int32_t>(predictor + ((nibble & 8) ? -delta : delta), INT16_MIN, INT16_MAX);
    step = std::clamp(step * kRemoteStepScale[nibble & 7] / 256, kRemoteMinStep, kRemoteMaxStep);
    return static_cast<int16_t>(predictor);
}

void RemoteSpeaker::reset() {
    decoder = {};
    queue.clear();
    primed = false;
    last = 0;
}

void RemoteSpeaker::receive(std::span<const uint8_t> data) {
    for (const uint8_t byte : data) {
        queue.push_back(decoder.decode(byte >> 4));
        queue.push_back(decoder.decode(byte & 15));
    }
    while (queue.size() > kSpeakerMaxQueue) queue.pop_front();
}

void mix_remote_speakers(std::span<RemoteSpeaker> speakers, uint32_t volume,
                         std::span<int16_t, 2 * kAxFrameSamples> stereo) {
    for (RemoteSpeaker& speaker : speakers) {
        if (!speaker.on || !speaker.playing) continue;
        // Packets arrive every 40 samples while frames take 18, so play starts one packet in.
        if (!speaker.primed) speaker.primed = speaker.queue.size() >= kSpeakerPrimeSamples;
        if (!speaker.primed) continue;
        int16_t frame[kAxRemoteFrameSamples] = {};
        const size_t available = std::min<size_t>(speaker.queue.size(), kAxRemoteFrameSamples);
        std::copy_n(speaker.queue.begin(), available, frame);
        speaker.queue.erase(speaker.queue.begin(), speaker.queue.begin() + static_cast<ptrdiff_t>(available));
        if (available < kAxRemoteFrameSamples) speaker.primed = false;  // ran dry: wait for a packet
        const int16_t start = std::exchange(speaker.last, frame[kAxRemoteFrameSamples - 1]);
        if (speaker.muted) continue;
        // Linear interpolation up to 32 kHz: output i lies 3i/16 samples into the frame,
        // between the sample before that point and the one at it.
        for (uint32_t i = 0; i < kAxFrameSamples; ++i) {
            const uint32_t position = i * kAxRemoteFrameSamples;
            const uint32_t index = position / kAxFrameSamples, fraction = position % kAxFrameSamples;
            const int32_t left = index == 0 ? start : frame[index - 1], right = frame[index];
            const int32_t value = left + (right - left) * static_cast<int32_t>(fraction) / int32_t{kAxFrameSamples};
            const int32_t scaled = value * static_cast<int32_t>(volume) / 127;
            stereo[2 * i] = clamp16(int32_t{stereo[2 * i]} + scaled);
            stereo[2 * i + 1] = clamp16(int32_t{stereo[2 * i + 1]} + scaled);
        }
    }
}

}  // namespace redshell::hle
