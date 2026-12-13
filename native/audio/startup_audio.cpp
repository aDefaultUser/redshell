#include "startup_audio.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace native {
namespace {
using View = std::span<const std::uint8_t>;
using Pcm = std::vector<std::int16_t>;
using Mix = std::vector<std::int32_t>;
constexpr int blockFrames = 96;
constexpr int panCenter = 23170;
constexpr std::int64_t retraceTime = 1'013'512;
constexpr std::int64_t blockTime = 182'250;

void require(bool valid, const char* message) {
    if (!valid) throw std::runtime_error(message);
}

View slice(View data, std::size_t offset, std::size_t length) {
    require(offset <= data.size() && length <= data.size() - offset, "Truncated menu sound");
    return data.subspan(offset, length);
}
View tail(View data, std::size_t offset) {
    require(offset <= data.size(), "Bad menu sound offset");
    return data.subspan(offset);
}
unsigned byte(View data, std::size_t offset) { return slice(data, offset, 1)[0]; }
unsigned u16(View bytes, std::size_t offset) {
    auto b = slice(bytes, offset, 2);
    return b[0] * 256u + b[1];
}
std::uint32_t u32(View bytes, std::size_t offset) {
    return (std::uint32_t(u16(bytes, offset)) << 16) | u16(bytes, offset + 2);
}
void tag(View data, std::string_view expected) {
    auto field = slice(data, 0, expected.size());
    require(std::equal(expected.begin(), expected.end(), field.begin()), "Unexpected menu sound format");
}
View section(View file, std::size_t field, std::string_view name) {
    auto block = slice(file, u32(file, field), u32(file, field + 4));
    tag(block, name);
    return block;
}
View entry(View base, View table, unsigned index) {
    require(index < u32(table, 0), "Menu sound table index out of range");
    return tail(base, u32(table, 8 + std::size_t(index) * 8));
}
std::int16_t clip(int value) { return static_cast<std::int16_t>(std::clamp(value, -32768, 32767)); }

// RSAR file IDs refer to entries in groups. Header and wave payloads have
// separate group offsets and lengths, even when they name the same sound.
struct SoundFile {
    View header, waves;
    View wave(unsigned index) const {
        tag(waves, "RWAR");
        auto table = tail(section(waves, 16, "TABL"), 8);
        auto data = section(waves, 24, "DATA");
        require(index < u32(table, 0), "Missing menu wave");
        auto at = 4 + std::size_t(index) * 12;
        auto wav = slice(data, u32(table, at + 4), u32(table, at + 8));
        tag(wav, "RWAV");
        return wav;
    }
    View data(std::string_view kind) const {
        tag(header, kind);
        return tail(section(header, 16, "DATA"), 8);
    }
};

struct Archive {
    View file, info;
    explicit Archive(View bytes) : file(bytes), info(tail(section(bytes, 24, "INFO"), 8)) { tag(bytes, "RSAR"); }
    View record(unsigned table, unsigned index) const {
        return entry(info, tail(info, u32(info, table * 8 + 4)), index);
    }
    View detail(View sound) const { return tail(info, u32(sound, 28)); }
    SoundFile load(unsigned id) const {
        auto descriptor = record(3, id);
        auto placement = entry(info, tail(info, u32(descriptor, 24)), 0);
        auto group = record(4, u32(placement, 0));
        auto item = entry(info, tail(info, u32(group, 36)), u32(placement, 4));
        require(u32(item, 0) == id, "Inconsistent menu sound group");
        const auto header = slice(file, u32(group, 16), u32(group, 20));
        const auto waves = slice(file, u32(group, 24), u32(group, 28));
        return {slice(header, u32(item, 4), u32(item, 8)), slice(waves, u32(item, 12), u32(item, 16))};
    }
};

std::size_t sampleIndex(std::uint32_t nibble) {
    require(nibble % 16 >= 2, "Wave address falls on packet header");
    return std::size_t(nibble / 16) * 14 + nibble % 16 - 2;
}

// A packet contains fourteen signed four-bit residuals, a predictor and a
// scale exponent. Both title channels and the bell loop mid-packet.
struct Wave {
    Pcm pcm;
    std::size_t loop = 0;
    unsigned rate = 32000;

    Wave(View wav, unsigned channel, unsigned channels, unsigned frequency = 32000, bool looping = true)
        : rate(frequency) {
        auto info = tail(section(wav, 16, "INFO"), 8);
        auto data = tail(section(wav, 24, "DATA"), 8);
        require(byte(info, 0) == 2 && byte(info, 1) == unsigned(looping) && byte(info, 2) == channels &&
                    u16(info, 4) == frequency && channel < channels,
                "Unsupported menu instrument");
        auto locations = tail(info, u32(info, 16));
        auto desc = tail(info, u32(locations, channel * 4));
        auto table = tail(info, u32(desc, 4));
        auto lastNibble = u32(info, 12);
        auto count = sampleIndex(lastNibble) + 1;
        loop = looping ? sampleIndex(u32(info, 8)) : count;
        require((!looping || loop < count) && count <= 32000u * 120, "Invalid menu wave duration");
        auto packets = slice(data, u32(desc, 0), std::size_t(lastNibble) / 2 + 1);
        decode(packets, table, count);
    }

    // Streams interleave channel blocks. Only the final block
    // uses the padded short stride recorded in HEAD.
    Wave(View stream, unsigned channel) {
        tag(stream, "RSTM");
        auto head = tail(section(stream, 16, "HEAD"), 8);
        auto data = section(stream, 32, "DATA");
        auto info = tail(head, u32(head, 4));
        const auto format = byte(info, 0);
        const auto channelCount = byte(info, 2);
        const auto looping = byte(info, 1);
        rate = u16(info, 4);
        require((format == 1 || format == 2) && looping <= 1 && channelCount >= 2 && channelCount <= 8 &&
                    (rate == 24000 || rate == 32000) && channel < 2,
                "Unsupported music stream");
        loop = looping ? u32(info, 8) : u32(info, 12);
        const auto count = u32(info, 12);
        const auto blocks = u32(info, 20);
        const auto stride = u32(info, 24);
        const auto length = u32(info, 28);
        const auto lastBytes = u32(info, 32);
        const auto lastFrames = u32(info, 36);
        const auto lastStride = u32(info, 40);
        require((!looping || loop < count) && count <= rate * 240 && blocks && blocks <= count && stride &&
                    stride % 8 == 0 && length == (format == 2 ? std::uint64_t(stride / 8) * 14 : stride / 2) &&
                    (blocks - 1) * std::uint64_t(length) + lastFrames == count && lastFrames && lastFrames <= length &&
                    lastBytes <= lastStride && lastStride <= stride,
                "Invalid music stream layout");
        const auto origin = u32(info, 16);
        require(origin >= u32(stream, 32), "Missing music stream data");
        data = tail(data, origin - u32(stream, 32));
        auto channels = tail(head, u32(head, 20));
        require(byte(channels, 0) == channelCount, "Missing music stream channels");
        auto descriptor = tail(head, u32(channels, 8 + 8 * channel));
        auto table = tail(head, u32(descriptor, 4));
        std::vector<std::uint8_t> packets;
        for (unsigned i = 0; i < blocks; ++i) {
            const bool last = i + 1 == blocks;
            const auto offset = channelCount * std::size_t(i) * stride + channel * (last ? lastStride : stride);
            const auto block = slice(data, offset, last ? lastBytes : stride);
            packets.insert(packets.end(), block.begin(), block.end());
        }
        if (format == 2) {
            decode(packets, table, count, true);
        } else {
            require(packets.size() == std::size_t(count) * 2, "Incomplete PCM stream");
            pcm.reserve(count);
            for (std::size_t i = 0; i < packets.size(); i += 2)
                pcm.push_back(static_cast<std::int16_t>(u16(packets, i)));
        }
    }

    void decode(View packets, View table, std::size_t count, bool streamed = false) {
        require(count && packets.size() >= (count - 1) / 14 * 8 + 2 + (count - 1) % 14 / 2,
                "Incomplete menu audio packets");
        std::array<std::int16_t, 16> coefficients{};
        for (std::size_t i = 0; i < coefficients.size(); ++i)
            coefficients[i] = static_cast<std::int16_t>(u16(table, 2 * i));
        int last = static_cast<std::int16_t>(u16(table, 36));
        int older = static_cast<std::int16_t>(u16(table, 38));
        pcm.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            const auto base = i / 14 * 8;
            const auto header = packets[base];
            if (!streamed && i == loop) {
                // Constant loop history means one decoded copy can be reused.
                require(header == u16(table, 40) && last == static_cast<std::int16_t>(u16(table, 42)) &&
                            older == static_cast<std::int16_t>(u16(table, 44)),
                        "Unsupported alternate loop history");
            }
            int code = (packets[base + 1 + i % 14 / 2] >> (i % 2 ? 0 : 4)) & 15;
            if (code >= 8) code -= 16;
            const auto predictor = (header >> 4) * 2;
            require(predictor < 16, "Invalid wave predictor");
            int prediction = int((std::int64_t(coefficients[predictor]) * last +
                                  std::int64_t(coefficients[predictor + 1]) * older + 1024) >>
                                 11);
            older = last;
            last = clip(prediction + code * (1 << (header & 15)));
            pcm.push_back(static_cast<std::int16_t>(last));
        }
    }
};

// The mixer reaches a target over one 3 ms block in integer steps. A small
// residual snaps to target only after a second block with no ramp.
struct Ramp {
    int level = 0, step = 0;
    void target(int destination) {
        const auto previous = step;
        auto diff = destination - level;
        step = diff / blockFrames;
        if (step == 0 && diff <= -blockFrames / 2 && level >= blockFrames) step = -1;
        if (step == 0 && previous == 0) level = destination;
    }
    int next() { return std::exchange(level, level + step); }
};

float fraction(unsigned value) {
    require(value <= 127, "Invalid instrument level");
    return float(value) / 127;
}
float squared(float value) { return value * value; }

// Only the attack and sustain settings of the supplied menu instruments
// are enabled. Faster rates are special cases in the original synthesizer.
float attackFactor(unsigned value) {
    switch (value) {
        case 10:
            return .9912546277046204f;
        case 30:
            return .9745150208473206f;
        case 70:
            return .937100887298584f;
        case 80:
            return .9267436265945435f;
        case 90:
            return .9159016013145447f;
        case 110:
            return .882462203502655f;
        case 115:
            return .8430188894271851f;
        case 100:
            return 0.9045203924179077f;
        case 120:
            return .755474985f;
        case 124:
            return 0.559213519f;
        case 126:
            return 0.329876989f;
        case 127:
            return 0;
        default:
            throw std::runtime_error("Unsupported menu attack");
    }
}
float fallRate(unsigned value) {
    require(value <= 127, "Invalid envelope fall rate");
    if (value == 127) return 65535;
    if (value == 126) return 24;
    if (value < 50) return (2 * value + 1) / 640.f;
    return 60.f / (126 - value) / 5;
}

struct Envelope {
    float attack, decay, sustain, release;
    float level = -904;
    bool attacking = true;

    // Rates are per millisecond. The amplitude lookup truncates a decibel
    // value to tenths before conversion to linear gain.
    float advance(bool released) {
        if (released)
            level -= 3 * release;
        else if (attacking) {
            for (unsigned i = 0; i < 3; ++i) {
                level *= attack;
                if (level > -.03125f) {
                    level = 0;
                    attacking = false;
                    break;
                }
            }
        } else
            level = std::max(sustain, level - 3 * decay);
        if (level <= -904) return 0;
        return static_cast<float>(std::pow(10., int(level / 10.f * 10.f) / 200.));
    }
};

struct Oscillator {
    unsigned increment;
    std::size_t pos = 0;
    unsigned phase = 0;
    float a = 0, b = 0, c = 0, d = 0;
    int next(const Wave& wave) {
        phase += increment;
        while (phase >= 65536) {
            phase -= 65536;
            a = b;
            b = c;
            c = d;
            d = pos < wave.pcm.size() ? wave.pcm[pos++] : 0;
            if (pos == wave.pcm.size()) pos = wave.loop;
        }
        const float t = phase / 65536.f;
        const float sample = b + .5f * t * (c - a + t * (2 * a - 5 * b + 4 * c - d + t * (3 * (b - c) + d - a)));
        return clip(int(sample + (sample < 0 ? -.5f : .5f)));
    }
};

// Each layer runs on its own sample clock. Muted layers keep time so they
// can be faded in without restarting the phrase.
struct StereoLayer {
    Wave left, right;
    Oscillator l, r;
    float master;
    Ramp gain;
    StereoLayer(View wave, unsigned rate, float level, bool looping = true)
        : left(wave, 0, 2, rate, looping),
          right(wave, 1, 2, rate, looping),
          l{rate * 65536u / 32000},
          r{l.increment},
          master(level) {}
    StereoLayer(View stream, float level)
        : left(stream, 0), right(stream, 1), l{left.rate * 65536 / 32000}, r{l.increment}, master(level) {}
    // A pitch other than one resamples the source by that factor from its start.
    void restart(float scale, float pitch = 1) {
        const auto increment = unsigned(float(left.rate) * pitch * 65536 / 32000);
        l = {increment};
        r = {increment};
        gain = {int(32767 * (master * scale))};
    }
    void add(std::span<std::int16_t> output, float scale, bool pulse = false) {
        gain.target(pulse ? int(32767.f * (master * scale)) : int(32767.0 * master * scale));
        for (unsigned i = 0; i < blockFrames; ++i) {
            auto volume = gain.next();
            output[2 * i] = clip(output[2 * i] + ((l.next(left) * volume) >> 15));
            output[2 * i + 1] = clip(output[2 * i + 1] + ((r.next(right) * volume) >> 15));
        }
    }
};

struct Selection {
    std::array<std::optional<StereoLayer>, 4> layers;

    explicit Selection(const Archive& archive) {
        auto sound = archive.record(0, 85);
        auto seq = archive.load(u32(sound, 4));
        tag(seq.header, "RSEQ");
        const auto data = section(seq.header, 16, "DATA");
        auto stream = tail(data, u32(data, 8));
        auto detail = archive.detail(sound);
        const auto bank = archive.load(u32(archive.record(1, u32(detail, 4)), 4));
        const auto instruments = bank.data("RBNK");
        auto commands = tail(stream, u32(detail, 0));
        std::array<unsigned, 4> parts{};
        for (unsigned i = 1; i < 4; ++i) {
            require(byte(commands, 0) == 0x88 && byte(commands, 1) == i, "Unsupported music tracks");
            parts[i] = u32(commands, 1) & 0xffffff;
            commands = tail(commands, 5);
        }
        for (unsigned i = 0; i < 4; ++i) {
            const auto phrase = i ? tail(stream, parts[i]) : commands;
            require(byte(phrase, 0) == 0x81 && byte(phrase, 2) == 60 && byte(phrase, 4) == 0,
                    "Unsupported menu music sequence");
            auto instrument = entry(instruments, instruments, byte(phrase, 1));
            require(byte(instrument, 12) == 60 && u32(instrument, 16) == 0x3f800000, "Unsupported menu music tuning");
            auto wave = bank.wave(u32(instrument, 0));
            const float volume =
                fraction(byte(sound, 20)) * fraction(byte(instrument, 13)) * squared(fraction(byte(phrase, 3)));
            layers[i].emplace(wave, i % 2 ? 16000u : 28000u, volume);
        }
    }
};

// A driver and a kart have separate no-repeat lists. For drivers without
// dedicated kart lines the second choice uses the driver's list again.
struct VoiceSet {
    std::uint64_t state{};
    unsigned used{}, last = 3;
    unsigned pick() {
        unsigned available = 3;
        for (unsigned i = 0; i < 3; ++i) available -= (used >> i) & 1;
        unsigned selected;
        do {
            unsigned skip = 0;
            if (available > 1) {
                state = state * 0x690379b2b2e3d431ULL + 0x508ebd;
                skip = unsigned(((state >> 32) * available) >> 32);
            }
            selected = 0;
            while ((used & (1u << selected)) || skip) {
                if (!(used & (1u << selected))) --skip;
                ++selected;
            }
        } while (selected == last);
        used |= 1u << selected;
        if (used == 7) used = 0;
        return last = selected;
    }
};

View bankInstrument(View data, unsigned program, unsigned key) {
    require(program < u32(data, 0), "Invalid voice bank program");
    auto ref = tail(data, 4 + 8 * program);
    auto table = tail(data, u32(ref, 4));
    if (byte(ref, 1) == 3) {
        require(key >= byte(table, 0) && key <= byte(table, 1), "Driver voice outside key range");
        ref = tail(table, 4 + 8 * (key - byte(table, 0)));
    } else if (byte(ref, 1) == 2) {
        const auto count = byte(table, 0);
        unsigned i = 0;
        while (i < count && key > byte(table, 1 + i)) ++i;
        require(i < count, "Missing driver voice region");
        ref = tail(table, ((count + 4) & ~3u) + 8 * i);
    }
    require(byte(ref, 1) == 1, "Unsupported driver voice instrument");
    return tail(data, u32(ref, 4));
}

struct DriverLine {
    Wave wave;
    unsigned increment;
    std::array<unsigned, 3> delay{};
    int center, echo;

    DriverLine(View wav, float gain, int pitch, unsigned ticks, View phrase)
        : wave(wav, 0, 1, 16000, false),
          increment(unsigned(32768 * std::exp2(pitch / 12.))),
          center(int(32767 * gain)),
          echo(int(32767 * gain * squared(fraction(byte(phrase, 13))))) {
        require(byte(phrase, 0) == 0x88 && byte(phrase, 5) == 0x88 && byte(phrase, 10) == 0xc0 &&
                    byte(phrase, 12) == 0xc1 && byte(phrase, 14) == 0x80 && byte(phrase, 24) == 0x80,
                "Unsupported voice echoes");
        auto blocks = [](unsigned t) { return t * 60000 / (120 * 48 * 3); };
        delay = {blocks(ticks), blocks(ticks + byte(phrase, 15)), blocks(ticks + byte(phrase, 25))};
    }

    static std::optional<DriverLine> load(const Archive& archive, unsigned id, bool kart) {
        const auto sound = archive.record(0, id);
        const auto detail = archive.detail(sound);
        const auto seq = archive.load(u32(sound, 4));
        tag(seq.header, "RSEQ");
        const auto data = section(seq.header, 16, "DATA");
        const auto stream = tail(data, u32(data, 8));
        auto code = tail(stream, u32(detail, 0));
        require(byte(code, 0) == 0x8a, "Unsupported voice setup");
        if (u32(code, 4) != 0xf0800e00) return {};
        const auto program = byte(code, 8);
        code = tail(code, 9);
        unsigned delay = 0;
        if (byte(code, 0) == 0xf0) {
            require(u32(code, 0) == 0xf0940c00 && u16(code, 4) == 0x00a2, "Unsupported voice condition");
            code = tail(code, 6);
            if (kart) code = tail(code, byte(code, 0) == 0x80 ? 2 : 4);
        }
        if (byte(code, 0) == 0x80) {
            delay = byte(code, 1);
            code = tail(code, 2);
        }
        if (byte(code, 0) != 0x89) return {};
        const auto phrase = tail(stream, u32(code, 0) & 0xffffff);
        if (u32(phrase, 0) != 0xf0800d00) return {};
        const unsigned key = 60 + byte(phrase, 4);
        const auto bank = archive.load(u32(archive.record(1, u32(detail, 4)), 4));
        const auto instrument = bankInstrument(bank.data("RBNK"), program, key);
        const int pitch = int(key) - int(byte(instrument, 12));
        require(pitch >= -24 && pitch <= 24 && u32(instrument, 16) == 0x3f800000, "Unsupported driver tuning");
        const auto echoes = tail(stream, u32(phrase, 5) & 0xffffff);
        return DriverLine(bank.wave(u32(instrument, 0)),
                          .85f * fraction(byte(sound, 20)) * fraction(byte(instrument, 13)), pitch, delay, echoes);
    }
};

struct DriverVoices {
    // Each pair gives the start of the two three-line groups in the sound archive.
    static constexpr unsigned first[24][2] = {
        {923, 1067}, {953, 1088}, {974, 1097}, {977, 0},    {956, 1091}, {965, 0}, {947, 1082}, {926, 1070},
        {962, 0},    {980, 0},    {929, 1073}, {971, 1094}, {950, 1085}, {959, 0}, {968, 0},    {935, 1079},
        {932, 0},    {938, 0},    {944, 0},    {983, 0},    {941, 0},    {989, 0}, {986, 0},    {992, 0}};
    unsigned id = 0;
    std::array<std::array<VoiceSet, 2>, 24> choices;
    std::array<std::array<std::array<std::optional<DriverLine>, 3>, 2>, 24> lines;
    const DriverLine* current = nullptr;
    unsigned elapsed = 0;
    std::array<Oscillator, 3> osc{};
    DriverVoices(const Archive& archive, bool retro) {
        // One generator is created every eight timer units during menu
        // initialization. These are the first seeds for each offline loader.
        const unsigned seed = retro ? 0x8786965u : 0x3246937u;
        for (unsigned i = 0; i < 24; ++i) {
            for (unsigned k = 0; k < 2; ++k) {
                choices[i][k].state = (seed + (4 * i + k) * 0x80000u) & 0xfffffffu;
                for (unsigned j = 0; j < 3; ++j) {
                    const auto start = first[i][k] ? first[i][k] : first[i][0];
                    lines[i][k][j] = DriverLine::load(archive, start + j, k != 0);
                }
            }
        }
    }
    void select(bool kart) {
        current = nullptr;
        if (id >= choices.size()) return;
        const auto which = choices[id][kart && first[id][1]].pick();
        auto& line = lines[id][kart][which];
        if (!line) return;
        current = &*line;
        for (auto& os : osc) os = {current->increment};
        elapsed = 0;
    }
    void add(std::span<std::int16_t> out) {
        if (!current) return;
        auto& line = *current;
        for (unsigned channel = 0; channel < 3; ++channel) {
            auto& os = osc[channel];
            if (elapsed < line.delay[channel] || os.pos >= line.wave.pcm.size()) continue;
            const int level = channel == 0 ? line.center : line.echo;
            for (unsigned i = 0; i < blockFrames; ++i) {
                int value = (os.next(line.wave) * level) >> 15;
                if (channel == 0) value = (value * panCenter) >> 15;
                if (channel != 2) out[2 * i] = clip(out[2 * i] + value);
                if (channel != 1) out[2 * i + 1] = clip(out[2 * i + 1] + value);
            }
        }
        ++elapsed;
        if (osc[1].pos >= line.wave.pcm.size()) current = nullptr;
    }
};

struct Track {
    unsigned position, time = 0, volume = 127;
    unsigned panStart = 0, panLength = 0;
    int transpose = 0, glide = -1;
    int attack = -1, decay = -1, sustain = -1, release = -1;
};

// Panning ramps for one block. The next block holds its rounded endpoint,
// then the control value becomes exact before the following update.
struct Pan {
    int level = -1, previous = 0, step = 0;
    void target(int gain) {
        if (level < 0)
            level = gain;
        else if (!step)
            level = previous;
        step = (gain - level) / blockFrames;
        previous = gain;
    }
    int next() { return std::exchange(level, level + step); }
};

// The common bank routes the current menu cues to one bell. Execute both
// tracks, including their shared phrase, from the supplied sequence.
class Sequence {
    View commands;
    View instrument;
    const Wave& wave;
    float master;
    unsigned tempo = 120;
    unsigned stop = 0;
    Mix mix;
    Mix* releaseBlocks = nullptr;
    unsigned* phraseBlocks = nullptr;

    unsigned block(unsigned ticks) const {
        if (!ticks) return 0;
        // The 160 BPM sequence advances at the end of the current 3 ms block.
        return (ticks * 60000u - (tempo == 160)) / (tempo * 48 * 3);
    }
    void play(const Track& track, unsigned key, unsigned velocity, unsigned length) {
        require(key <= 127 && length > 0 && track.time + length <= 512, "Bad menu note");
        const auto start = block(track.time);
        const auto end = stop ? std::min(stop, block(track.time + length)) : block(track.time + length);
        if (stop && start >= stop) return;
        if (phraseBlocks) *phraseBlocks = std::max(*phraseBlocks, end);
        const auto pitch = int(key) + track.transpose - int(byte(instrument, 12));
        require(pitch >= -48 && pitch <= 48, "Unsupported menu pitch");
        Oscillator osc{unsigned(wave.rate * 65536. / 32000 * std::exp2(pitch / 12.))};
        const auto setting = [&](int overrideValue, unsigned field) {
            return overrideValue < 0 ? byte(instrument, field) : static_cast<unsigned>(overrideValue);
        };
        auto sustain = setting(track.sustain, 6);
        require(sustain == 5 || sustain == 10 || sustain == 20 || sustain == 127, "Unsupported menu sustain");
        Envelope env{attackFactor(setting(track.attack, 4)), fallRate(setting(track.decay, 5)),
                     sustain == 5 ? -562.f
                                  : (sustain == 10   ? -442.f
                                     : sustain == 20 ? -321.f
                                                     : 0.f),
                     fallRate(setting(track.release, 7))};
        auto amplitude =
            (squared(fraction(velocity)) * fraction(byte(instrument, 13))) * (squared(fraction(track.volume)) * master);
        Ramp volume;
        Pan left, right;
        for (unsigned at = start; at < start + 1024; ++at) {
            // A replacement focus sound releases an active note in one block.
            if (releaseBlocks) {
                auto& tails = *releaseBlocks;
                if (tails.size() < (at + 1) * blockFrames * 2) tails.resize((at + 1) * blockFrames * 2);
                auto tailOsc = osc;
                auto tailGain = volume;
                tailGain.target(0);
                for (unsigned i = 0; i < blockFrames; ++i) {
                    auto sample = ((tailOsc.next(wave) * tailGain.next() >> 15) * panCenter) >> 15;
                    auto pos = 2 * (at * blockFrames + i);
                    tails[pos] += sample;
                    tails[pos + 1] += sample;
                }
            }
            const bool released = at >= end;
            const auto next = env.advance(released);
            if (track.glide >= 0) {
                const int tick = int(std::min<unsigned>(((at - start + 1) * tempo * 48 * 3 - 1) / 60000, length));
                const int shift =
                    ((track.glide - int(key)) * 256 * (int(length) - tick) + pitch * 256 * int(length)) / int(length);
                osc.increment = unsigned(wave.rate * 65536. / 32000 * std::exp2(shift / 3072.));
            }
            if (at == start && track.glide >= 0) volume.level = int(32767 * (amplitude * next));
            if (at == start && !env.attack) volume.level = int(32767 * amplitude);
            volume.target(int(32767 * (amplitude * next)));
            if (track.panLength) {
                // Each track holds its last pan when the phrase ends.
                auto ticks = std::min((at + 1) * tempo * 48 * 3 / 60000 - track.panStart, 77u);
                const int pan = 63 - int(127 * ticks / track.panLength);
                const int index = std::clamp(128 - int(std::round(128.f * pan / 63)), 0, 256);
                left.target(int(std::sqrt(float(index)) * 2048));
                right.target(int(std::sqrt(float(256 - index)) * 2048));
            } else {
                left.target(panCenter);
                right.target(panCenter);
            }
            if (mix.size() < (at + 1) * blockFrames * 2) mix.resize((at + 1) * blockFrames * 2);
            for (unsigned i = 0; i < blockFrames; ++i) {
                const auto sample = clip((osc.next(wave) * volume.next()) >> 15);
                const auto pos = 2 * (at * blockFrames + i);
                mix[pos] += (sample * left.next()) >> 15;
                mix[pos + 1] += (sample * right.next()) >> 15;
            }
            if (released && next == 0) return;
        }
        throw std::runtime_error("Excessively long menu note");
    }

public:
    Sequence(View stream, View bell, const Wave& sample, float volume)
        : commands(stream), instrument(bell), wave(sample), master(volume) {}

    Mix render(unsigned offset, unsigned interrupt = 0, Mix* tails = nullptr, unsigned* length = nullptr,
               int transpose = 0) {
        stop = interrupt;
        releaseBlocks = tails;
        phraseBlocks = length;
        std::array<Track, 2> tracks{{{offset}, {0}}};
        unsigned count = 1;
        for (unsigned index = 0; index < count; ++index) {
            auto& track = tracks[index];
            auto read = [&]() { return byte(commands, track.position++); };
            auto address = [&]() {
                auto high = read();
                auto low = read();
                return (high << 16) | (low << 8) | read();
            };
            for (int command = 0;; ++command) {
                require(command < 64, "Unterminated menu sequence");
                auto op = read();
                if (op == 0xff) break;
                if (op < 0x80) {
                    auto velocity = read();
                    auto length = read();
                    play(track, op, velocity, length);
                    track.time += length;
                } else
                    switch (op) {
                        case 0x80:
                            track.time += read();
                            break;
                        case 0x81:
                            require(read() == (byte(instrument, 6) == 127  ? 2u
                                               : byte(instrument, 6) == 20 ? 1u
                                                                           : 3u),
                                    "Unsupported menu instrument");
                            break;
                        case 0x88:
                            require(count == 1 && read() == 1, "Unexpected additional track");
                            tracks[count++].position = address();
                            break;
                        case 0x89:
                            track.position = address();
                            break;
                        case 0xa1:
                            require(read() == 0xc3 && read() == 0, "Unexpected variable command");
                            track.transpose = transpose;
                            break;
                        case 0xf0:
                            // The offline title departure uses the default (zero) branch.
                            require(read() == 0x90 && read() == 16 && read() == 0 && read() > 0 && read() == 0xa2 &&
                                        read() == 0x89,
                                    "Unsupported menu branch");
                            address();
                            break;
                        case 0xc0:
                            require(read() == 127, "Unsupported initial menu pan");
                            break;
                        case 0xa3:
                            require(read() == 0xc0 && read() == 0 && read() == 0, "Unsupported menu pan sweep");
                            track.panStart = track.time;
                            track.panLength = read();
                            require(track.panLength == 112, "Invalid menu pan duration");
                            break;
                        case 0xc1:
                            track.volume = read();
                            break;
                        case 0xc3:
                            track.transpose = static_cast<std::int8_t>(read());
                            break;
                        case 0xc9:
                            track.glide = read();
                            require(track.glide <= 127, "Invalid menu glide");
                            break;
                        case 0xd0:
                            track.attack = read();
                            break;
                        case 0xd1:
                            track.decay = read();
                            break;
                        case 0xd2:
                            track.sustain = read();
                            break;
                        case 0xd3:
                            track.release = read();
                            break;
                        case 0xe1:
                            tempo = u16(commands, track.position);
                            track.position += 2;
                            require(tempo >= 60 && tempo <= 240, "Bad menu tempo");
                            break;
                        default:
                            throw std::runtime_error("Unsupported menu sequence command");
                    }
            }
        }
        return std::move(mix);
    }
};

// The cup dialogue has a steady idle voice. Its confirmation releases
// that loop and starts an independent rev with two bell arpeggios.
struct CupSound {
    struct Motor {
        Wave wave;
        float master;
        Envelope env;
        Oscillator osc{0};
        Ramp gain;
        unsigned age = 0;
        float level = 1;

        Motor(const SoundFile& bank, View data, float volume, unsigned attack)
            : wave(bank.wave(u32(data, 0)), 0, 1, 22050),
              master(volume * fraction(byte(data, 13))),
              env{attackFactor(attack), fallRate(byte(data, 5)), 0, fallRate(byte(data, 7))} {
            require(byte(data, 6) == 127 && byte(data, 12) == 60 && u32(data, 16) == 0x3f800000,
                    "Unsupported motor tuning");
        }
        void reset() {
            age = 0;
            osc = {wave.rate * 65536 / 32000};
            gain = {};
            env.level = -904;
            env.attacking = true;
            level = 1;
        }
        void advance(bool released) {
            int target = int(32767.f * (level * master * env.advance(released)));
            if (!age) gain.level = target;
            gain.target(target);
            ++age;
        }
        int next() { return (((osc.next(wave) * gain.next()) >> 15) * panCenter) >> 15; }
    };
    Motor idle, rev;
    std::array<Mix, 2> bells;
    unsigned glide, shift, fadeTicks, target;
    bool running = false;
    static View commands(const Archive& a, unsigned sound) {
        auto seq = a.load(u32(a.record(0, sound), 4));
        tag(seq.header, "RSEQ");
        auto block = section(seq.header, 16, "DATA");
        return tail(block, u32(block, 8));
    }
    static View sequence(const Archive& a, unsigned sound) {
        return tail(commands(a, sound), u32(a.detail(a.record(0, sound)), 0));
    }
    explicit CupSound(const Archive& a)
        : CupSound(a, a.load(u32(a.record(1, u32(a.detail(a.record(0, 209)), 4)), 4))) {}
    CupSound(const Archive& a, const SoundFile& bank)
        : idle(bank, bankInstrument(bank.data("RBNK"), 0, 60), fraction(byte(a.record(0, 209), 20)),
               byte(sequence(a, 209), 3)),
          rev(bank, bankInstrument(bank.data("RBNK"), 1, 60), fraction(byte(a.record(0, 210), 20)), 127) {
        const auto setup = sequence(a, 210);
        require(u16(setup, 0) == 0x8801 && u16(setup, 5) == 0x8802 && u32(setup, 10) == 0x8101c801 &&
                    byte(setup, 14) == 0xc9 && u16(setup, 19) == 0xa3c1 && byte(setup, 16) >= byte(setup, 15),
                "Unsupported motor sequence");
        glide = byte(setup, 18);
        shift = byte(setup, 16) - byte(setup, 15);
        target = byte(setup, 21);
        fadeTicks = u16(setup, 22);
        require(glide && shift <= 12 && target <= 127 && fadeTicks, "Invalid rev envelope");
        auto data = bankInstrument(bank.data("RBNK"), 2, 60);
        const Wave wave(bank.wave(u32(data, 0)), 0, 1);
        for (unsigned i = 0; i < 2; ++i)
            bells[i] = Sequence(commands(a, 210), data, wave, rev.master).render(u32(setup, 1 + 5 * i) & 0xffffff);
    }
    void reset() {
        idle.reset();
        rev.reset();
        running = false;
    }
    void advance(bool releaseIdle, bool releaseRev) {
        idle.advance(releaseIdle);
        if (!running) return;
        if (!releaseRev) {
            const auto tick = ((rev.age + 1) * 120 * 48 * 3 - 1) / 60000;
            const auto pitch = shift * 256 * std::min(tick, glide) / glide;
            rev.osc.increment = unsigned((rev.wave.rate * 65536. / 32000) * std::exp2(pitch / 3072.));
            const auto part = std::min(tick - std::min(tick, glide), fadeTicks);
            rev.level = squared(fraction(127 - (127 - target) * part / fadeTicks));
        }
        rev.advance(releaseRev);
    }
    int next(unsigned i) {
        int sample = idle.next();
        if (!running) return sample;
        sample += rev.next();
        const auto index = ((rev.age - 1) * blockFrames + i) * 2;
        for (const auto& track : bells)
            if (index < track.size()) sample += track[index];
        return sample;
    }
};

struct Bell {
    View data;
    Wave wave;

    explicit Bell(const SoundFile& bank)
        : data(entry(bank.data("RBNK"), bank.data("RBNK"), 3)), wave(bank.wave(u32(data, 0)), 0, 1) {
        require(byte(data, 8) == 0 && u32(data, 16) == 0x3f800000, "Unsupported bell tuning");
    }
    explicit Bell(const Archive& archive)
        : Bell(archive.load(u32(archive.record(1, u32(archive.detail(archive.record(0, 8)), 4)), 4))) {}
    Mix popup(const Archive& archive, unsigned id) const {
        auto sound = archive.record(0, id);
        auto volume = fraction(byte(sound, 20));
        auto bank = archive.load(u32(archive.record(1, u32(archive.detail(sound), 4)), 4));
        auto ins = bankInstrument(bank.data("RBNK"), 1, 60);
        Wave sweep(bank.wave(u32(ins, 0)), 0, 1, 22050);
        const auto stream = CupSound::commands(archive, id);
        auto start = u32(archive.detail(sound), 0);
        auto setup = tail(stream, start);
        require(u16(setup, 0) == 0x8801 && u16(setup, 5) == 0x8101, "Missing help popup track");
        auto top = Sequence(stream, data, wave, volume).render(u32(setup, 1) & 0xffffff);
        auto bottom = Sequence(stream, ins, sweep, volume).render(start + 5);
        top.resize(std::max(top.size(), bottom.size()));
        for (std::size_t i = 0; i < bottom.size(); ++i) top[i] += bottom[i];
        return top;
    }
    Mix render(const Archive& archive, unsigned id, unsigned interrupt = 0, Mix* tails = nullptr,
               unsigned* length = nullptr) const {
        const auto sound = archive.record(0, id);
        const auto track = archive.load(u32(sound, 4));
        tag(track.header, "RSEQ");
        auto block = section(track.header, 16, "DATA");
        auto stream = tail(block, u32(block, 8));
        return Sequence(stream, data, wave, fraction(byte(sound, 20)))
            .render(u32(archive.detail(sound), 0), interrupt, tails, length);
    }
};

// The display and mixer use different periods. Retain the fractional
// alignment of the cue when converting its age back to menu steps.
unsigned retrace(std::int64_t block, std::int64_t phase) {
    return static_cast<unsigned>(std::max<std::int64_t>(0, ((block + 1) * blockTime - 1 - phase) / retraceTime));
}

enum class MusicEvent { start, title, license, back, empty, occupied, created, returned };
struct Music {
    Wave left, right;
    float master;
    bool retro, idle;
    std::size_t position = 0;
    unsigned delay = 2;
    Ramp gain;
    MusicEvent event = MusicEvent::start;
    std::int64_t age = 0;
    std::int64_t phase = 0;
    unsigned skipped = 0;

    static View song(const Archive& archive) {
        auto sound = archive.record(0, 0x54);
        auto file = archive.load(u32(sound, 4));
        auto data = file.data("RWSD");
        auto soundData = entry(data, data, u32(archive.detail(sound), 0));
        auto instruments = tail(data, u32(soundData, 20));
        return file.wave(u32(entry(data, instruments, 0), 0));
    }
    Music(View wav, float base, bool mod, bool timeout)
        : left(wav, 0, 2), right(wav, 1, 2), master(base), retro(mod), idle(timeout) {
        gain.level = int(32767 * master);
        trigger(MusicEvent::start);
    }
    Music(const Archive& archive, bool mod, bool timeout)
        : Music(song(archive), fraction(byte(archive.record(0, 0x54), 20)), mod, timeout) {}

    void trigger(MusicEvent next) {
        event = next;
        age = 0;
        skipped = 0;
        // Block-only callers use the alignment measured on the default route.
        switch (next) {
            case MusicEvent::start:
                phase = retro ? (idle ? 0 : 88'000) : 168'000;
                break;
            case MusicEvent::title:
                phase = retro ? 28'000 : 143'654;
                break;
            case MusicEvent::empty:
            case MusicEvent::occupied:
            case MusicEvent::created:
            case MusicEvent::returned:
            case MusicEvent::license:
                phase = retro ? 164'000 : 82'604;
                break;
            case MusicEvent::back:
                phase = retro ? 90'630 : 28'916;
                break;
        }
    }

    float scale() const {
        const auto t = skipped + retrace(age, phase);
        switch (event) {
            case MusicEvent::start: {
                if (t < 2 || t >= 30) return 1;
                auto scale = 1.f - float(t - 1) / 3000;
                if (!retro && t < 21) scale *= 1.f - float(t - 2) / 2000;
                return scale;
            }
            case MusicEvent::title: {
                if (t < 13) return 1;
                return 1.f - .015f * std::min(30u, t - 12);
            }
            case MusicEvent::created:
                if (retro) {
                    if (t >= 2 && t < 10) return 1 - float(t - 1) / 1000;
                    return t < 13 ? 1 : 1.f - .015f * std::min(30u, t - 12);
                }
                if (t < 2) return 1;
                if (t < 12) return 1.f - .015f * (t - 1);
                return .85f - .01f * std::min(30u, t - 11);
            case MusicEvent::returned: {
                if (!t) return 1;
                // Restarting this fade after the page animation changes its slope.
                float level = 1.01f;
                for (unsigned i = 0; i < std::min(11u, t); ++i) level -= .46f / 30;
                if (t <= 11) return level;
                return level - float(std::min(30u, t - 11)) * ((level - .55f) / 30);
            }
            case MusicEvent::empty:
            case MusicEvent::occupied:
            case MusicEvent::license: {
                const unsigned start = event == MusicEvent::empty      ? 36
                                       : retro                         ? 48
                                       : event == MusicEvent::occupied ? 37
                                                                       : 36;
                if (t < start || t >= start + 29) return .55f;
                return .55f + float(start + 29 - t) / 3000;
            }
            case MusicEvent::back: {
                if (t < 14) return .55f;
                auto scale = .55f + .015f * std::min(30u, t - 13);
                if (!retro && t >= 16 && t < 34) scale *= 1.f - float(t - 15) / 2000;
                return scale;
            }
        }
        return 1;
    }

    void restart(MusicEvent next, std::int64_t alignment) {
        position = 0;
        delay = 2;
        gain = {int(32767 * master)};
        trigger(next);
        phase = alignment;
    }

    void block(std::span<std::int16_t, 2 * blockFrames> stereo, float fade = 1) {
        gain.target(int(32767 * (master * scale() * fade)));
        ++age;
        for (unsigned i = 0; i < blockFrames; ++i) {
            auto level = gain.next();
            if (delay) {
                --delay;
                stereo[2 * i] = stereo[2 * i + 1] = 0;
                continue;
            }
            stereo[2 * i] = clip((left.pcm[position] * level) >> 15);
            stereo[2 * i + 1] = clip((right.pcm[position] * level) >> 15);
            if (++position == left.pcm.size()) position = left.loop;
        }
    }
};
using Time = std::int64_t;
constexpr Time never = (Time{1} << 60);
// A countdown sound has a center tone and two slightly detuned side
// voices. The two successive notes are tied and share a sample cursor.
struct Countdown {
    struct Part {
        Wave wave;
        Oscillator osc;
        Envelope env;
        int left, right;
        float first, second;
        unsigned start, change, stop;
        float scale = 1;
        Ramp volume{};
        bool ended = false;
    };
    std::vector<Part> parts;
    unsigned elapsed = 0;
    bool playing = false;
    Countdown(const Archive& archive, unsigned sound) {
        const auto setup = CupSound::sequence(archive, sound);
        const auto stream = CupSound::commands(archive, sound);
        const auto desc = archive.record(0, sound);
        const auto bank = archive.load(u32(archive.record(1, u32(archive.detail(desc), 4)), 4));
        const auto master = fraction(byte(desc, 20));
        require(u16(setup, 0) == 0x8801 && u16(setup, 5) == 0x8802, "Missing countdown tracks");
        const auto jump = [&](View code) { return tail(stream, u32(code, 0) & 0xffffff); };
        const auto block = [](unsigned ticks) { return ticks * 60000 / (120 * 48 * 3); };
        parts.reserve(3);
        for (unsigned track = 0; track < 3; ++track) {
            auto notes = track ? jump(tail(setup, track == 1 ? 1 : 6)) : tail(setup, 10);
            int pan = 0;
            unsigned delay = 0, detune = 0;
            if (track) {
                require(byte(notes, 0) == 0xc0, "Missing countdown pan");
                pan = int(byte(notes, 1)) - 64;
                notes = tail(notes, 2);
                if (byte(notes, 0) == 0x80) {
                    delay = byte(notes, 1);
                    notes = tail(notes, 2);
                }
                require(byte(notes, 0) == 0xc4, "Missing countdown pitch adjustment");
                detune = byte(notes, 1);
                notes = tail(notes, 2);
                if (byte(notes, 0) == 0x89) notes = jump(notes);
            }
            const auto config = jump(notes);
            require(byte(notes, 0) == 0x8a && byte(config, 0) == 0x81 && byte(config, 2) == 0xd3 &&
                        byte(config, 4) == 0xc1 && u16(config, 6) == 0xc801 && byte(config, 8) == 0xfd,
                    "Unsupported countdown instrument");
            notes = tail(notes, 4);
            const auto key = byte(notes, 0);
            require(key <= 127 && key == byte(notes, 3) && byte(notes, 6) == 0xff && detune <= 64,
                    "Unsupported countdown phrase");
            const auto instrument = bankInstrument(bank.data("RBNK"), byte(config, 1), key);
            Wave wave(bank.wave(u32(instrument, 0)), 0, 1, 22050);
            const int pitch = int(key) - int(byte(instrument, 12));
            require(pitch >= -36 && pitch <= 36, "Bad countdown pitch");
            Oscillator osc{unsigned(wave.rate * 65536. / 32000 * std::exp2((pitch * 256 + int(detune) * 4) / 3072.))};
            const int index = std::clamp(128 - int(std::round(128.f * pan / 63)), 0, 256);
            const int left = int(std::sqrt(float(index)) * 2048), right = int(std::sqrt(float(256 - index)) * 2048);
            Envelope env{0, 0, 0, fallRate(byte(config, 3))};
            const auto gain = master * fraction(byte(instrument, 13)) * squared(fraction(byte(config, 5)));
            const auto first = squared(fraction(byte(notes, 1))) * gain;
            const auto second = squared(fraction(byte(notes, 4))) * gain;
            const auto change = block(delay + byte(notes, 2));
            const auto stop = block(delay + byte(notes, 2) + byte(notes, 5));
            require(stop > change && stop <= 1024, "Bad countdown duration");

            parts.push_back({std::move(wave), osc, env, left, right, first, second, block(delay), change, stop});
        }
    }
    void start() {
        elapsed = 0;
        playing = true;
        for (auto& p : parts) {
            p.osc = {p.osc.increment};
            p.env.level = -904;
            p.env.attacking = true;
            p.scale = 1;
            p.volume = {int(32767 * p.first)};
            p.ended = false;
        }
    }
    void add(std::span<std::int32_t, 2 * blockFrames> output, float scale) {
        if (!playing) return;
        bool active = false;
        for (auto& p : parts) {
            if (p.ended) continue;
            active = true;
            if (elapsed < p.start) continue;
            if (elapsed < p.stop) p.scale = scale;
            const auto amp = p.env.advance(elapsed >= p.stop);
            p.volume.target(int(32767 * ((elapsed < p.change ? p.first : p.second) * amp * p.scale)));
            for (unsigned i = 0; i < blockFrames; ++i) {
                int value = p.osc.next(p.wave) * p.volume.next() >> 15;
                output[2 * i] += value * p.left >> 15;
                output[2 * i + 1] += value * p.right >> 15;
            }
            if (elapsed >= p.stop && amp == 0) p.ended = true;
        }
        playing = active;
        ++elapsed;
    }
};

// Each vehicle selects a family of seven sequences. Idle and rev belong to
// the grid, and the other phrases follow throttle and relative road speed.
struct Engine {
    enum Sound : unsigned { up, loop, straight, off, down, idle, rev };
    struct Tuning {
        unsigned family;
        float scale, ceiling;
    };
    static constexpr Tuning vehicles[] = {
        {1, 1.1f, 2},    {1, 1, 2},       {1, .8f, 2},    {1, 1.2f, 2},    {0, 1, 2.4f},   {0, .9f, 2.6f},
        {2, 1, 2.6f},    {2, 1, 2.6f},    {2, .9f, 2.6f}, {0, 1, 2.2f},    {0, 1, 2.4f},   {0, 1, 2.6f},
        {0, 1, 2.6f},    {0, 1, 2.6f},    {0, 1, 2.6f},   {0, 1, 2.6f},    {0, 1, 2.6f},   {0, 1, 2.6f},
        {4, 1.1f, 2.4f}, {4, 1, 2.2f},    {4, .9f, 2},    {5, 1, 1.8f},    {4, .9f, 1.8f}, {4, .9f, 1.8f},
        {3, 1.1f, 1.9f}, {3, 1.1f, 1.9f}, {4, 1.4f, 2},   {5, 1.1f, 1.8f}, {4, 1, 1.8f},   {5, .9f, 1.8f},
        {0, 1, 2.6f},    {0, 1, 2.6f},    {0, 1, 2.6f},   {0, 1, 2.6f},    {0, 1, 2.6f},   {0, 1, 2.6f}};
    struct Note {
        unsigned duration;
        int key;
        float gain;
    };
    struct Phrase {
        std::array<Note, 4> notes{};
        unsigned count = 0, program = 0;
        int slide = 0, root = 0;
        Envelope envelope{};
    };
    std::array<std::optional<Wave>, 56> waves;
    std::array<Phrase, 42> phrases;
    Phrase secondary;
    Phrase readPhrase(View seq, const SoundFile& bank, float volume) {
        Phrase phrase;
        unsigned attack = 128, release = 128;
        int glide = -1;
        for (std::size_t pos = 0;;) {
            unsigned op = byte(seq, pos++);
            if (op == 0x81)
                phrase.program = byte(seq, pos++);
            else if (op == 0xd0)
                attack = byte(seq, pos++);
            else if (op == 0xd3)
                release = byte(seq, pos++);
            else if (op == 0xc8) {
                require(byte(seq, pos++) == 1, "Bad engine legato");
            } else if (op == 0xc9)
                glide = int(byte(seq, pos++));
            else {
                require(op <= 127 && phrase.count < phrase.notes.size(), "Bad engine note");
                auto& note = phrase.notes[phrase.count++];
                note.key = int(op);
                note.gain = volume * squared(fraction(byte(seq, pos++)));
                unsigned duration = byte(seq, pos++);
                if (duration & 128) duration = ((duration & 127) << 7) + byte(seq, pos++);
                note.duration = duration;
                if (!duration || byte(seq, pos) >= 128) break;
            }
        }
        require(phrase.program && phrase.program < waves.size(), "Invalid engine program");
        if (glide >= 0) {
            require(glide >= 36 && glide <= 72 && phrase.notes[0].duration, "Invalid engine glide");
            phrase.slide = (glide - phrase.notes[0].key) * 256;
        }
        const auto instrument = bankInstrument(bank.data("RBNK"), phrase.program, 60);
        auto& wave = waves.at(phrase.program);
        if (!wave) {
            auto wav = bank.wave(u32(instrument, 0));
            auto info = tail(section(wav, 16, "INFO"), 8);
            const auto rate = u16(info, 4);
            require(rate == 16000 || rate == 22050, "Unsupported engine frequency");
            wave.emplace(wav, 0, 1, rate, byte(info, 1));
        }
        phrase.root = int(byte(instrument, 12));
        require(phrase.root >= 48 && phrase.root <= 72 && byte(instrument, 6) == 127 && byte(instrument, 13) == 127 &&
                    u32(instrument, 16) == 0x3f800000,
                "Unsupported engine instrument");
        for (unsigned i = 0; i < phrase.count; ++i)
            require(phrase.notes[i].key >= 36 && phrase.notes[i].key <= 72, "Bad engine key");
        if (attack == 128) attack = byte(instrument, 4);
        if (release == 128) release = byte(instrument, 7);
        phrase.envelope = {attackFactor(attack), fallRate(byte(instrument, 5)), 0, fallRate(release)};
        return phrase;
    }
    explicit Engine(const Archive& archive) {
        const auto bank = archive.load(u32(archive.record(1, u32(archive.detail(archive.record(0, 296)), 4)), 4));
        for (unsigned i = 0; i < phrases.size(); ++i) {
            auto id = 296 + i;
            auto seq = CupSound::sequence(archive, id);
            auto volume = fraction(byte(archive.record(0, id), 20));
            if (i % 7 == rev && i / 7 >= 2) {
                const bool layered = i / 7 == 2;
                require(byte(seq, 0) == (layered ? 0x88 : 0x89), "Invalid engine branch");
                if (layered) secondary = readPhrase(tail(seq, 5), bank, volume);
                seq = tail(CupSound::commands(archive, id), u32(seq, layered ? 1 : 0) & 0xffffff);
            }
            phrases[i] = readPhrase(seq, bank, volume);
        }
    }
    struct Voice {
        const Wave* wave = nullptr;
        const Phrase* phrase = nullptr;
        Oscillator osc{0};
        Ramp gain;
        Envelope envelope{};
        unsigned age = 0;
        float level = 0;
        bool released = false;

        void advance(float pitch, float volume) {
            if (!wave) return;
            if (!released) {
                // Notes play legato. The glide changes the sample rate of
                // the active loop without resetting its position.
                auto tick = ((std::uint64_t(age) + 1) * 120 * 48 * 3 - 1) / 60000;
                unsigned i = 0;
                while (i + 1 < phrase->count && tick >= phrase->notes[i].duration) tick -= phrase->notes[i++].duration;
                const auto& note = phrase->notes[i];
                int key = (note.key - phrase->root) * 256;
                if (!i && phrase->slide && tick < note.duration)
                    key += phrase->slide * int(note.duration - tick) / int(note.duration);
                const float shift = std::exp2(float(key) / 3072.f);
                osc.increment = unsigned(wave->rate / 32000.f * 65536 * (shift * pitch));
                level = note.gain * volume;
            }
            int target = int(32767 * (envelope.advance(released) * level));
            if (!age) gain.level = target;
            gain.target(target);
            ++age;
            if (released && !gain.level && !target) wave = nullptr;
        }
        int next() {
            if (!wave) return 0;
            return ((osc.next(*wave) * gain.next() >> 15) * panCenter) >> 15;
        }
    };
    std::array<Voice, 8> voices{};
    void start(const Phrase& phrase) {
        auto slot = std::min_element(voices.begin(), voices.end(), [](const Voice& a, const Voice& b) {
            if (!a.wave || !b.wave) return !a.wave && b.wave;
            if (a.released != b.released) return a.released;
            return a.gain.level < b.gain.level;
        });
        *slot = {};
        slot->wave = &*waves[phrase.program];
        slot->phrase = &phrase;
        slot->envelope = phrase.envelope;
    }
    struct Input {
        unsigned vehicle;
        float ratio;
        bool accelerate;
    };
    std::optional<Input> latest, queued, control;
    unsigned engineClass = 0;
    Time gridAt = never, goAt = never;
    struct Motion {
        unsigned frame = 0, index = 42;
        float charge = 0, speedPitch = 1, pitch = 1, target = 0, step = 0, volume = 1;
        bool pressed = false;
        float value = .1f, destination = .1f;
        float wobble() {
            if (value < destination) {
                value += .005f;
                if (value < destination) return value;
            } else {
                value -= .005f;
                if (value > destination) return value;
            }
            value = destination;
            destination += destination * destination;
            if (destination > 1) destination -= 1;
            if (value < .026302524f) destination += .026302524f;
            return value;
        }
        void track(float next, float ratio, float ceiling) {
            if (std::abs(speedPitch - next) < .005f) {
                target = next;
                step = 0;
            } else if (std::abs(target - next) > .005f) {
                target = next;
                step = (next - speedPitch) / (next < speedPitch ? 40.f : ratio > 1 ? 25.f : 8.f);
            }
            speedPitch = std::clamp(step == 0 ? next : speedPitch + step, 1.f, ceiling);
        }
    } motor;
    void reset(Time grid = never) {
        gridAt = grid;
        goAt = never;
        motor = {};
        voices = {};
    }
    void update(const Input& input, bool driving) {
        auto& m = motor;
        ++m.frame;
        const auto tuning = vehicles[input.vehicle];
        Sound sound;
        m.volume = 1;
        if (!driving) {
            m.charge = input.accelerate ? std::min(1.f, m.charge + (.02f - .018f * m.charge)) : m.charge * .96f;
            m.speedPitch = 1 + m.charge;
            sound = m.charge > .2f ? rev : idle;
        } else {
            constexpr float power[] = {.63f, .81f, 1.f};
            constexpr float coast[] = {.44f, .63f, .81f};
            const float ratio = std::abs(input.ratio);
            float upper = 1 + (tuning.ceiling - 1) * power[engineClass];
            float factor = input.accelerate ? upper : 1 + (tuning.ceiling - 1) * coast[engineClass];
            m.track(1 + (factor - 1) * ratio, input.ratio, 1.3f * upper);
            if (input.accelerate) {
                if (m.index % 7 == rev)
                    sound = loop;
                else if (input.ratio < 0)
                    sound = up;
                else if (!m.pressed || m.index % 7 == idle)
                    sound = ratio < .2f ? loop : up;
                else
                    sound = Sound(m.index % 7);
                m.volume = std::clamp(.7f + (1 - ratio), .7f, 1.f);
            } else {
                sound = ratio < .1f ? idle : ratio < .3f ? down : off;
                if (sound != idle) m.volume = .85f;
            }
        }
        m.volume *= std::min(1.f, m.frame / 120.f);
        m.pitch = tuning.scale * m.speedPitch + m.wobble() / 5;
        m.pressed = input.accelerate;
        const auto index = tuning.family * 7 + sound;
        if (index == m.index) return;
        for (auto& voice : voices) voice.released = true;
        start(phrases[index]);
        if (index == 2 * 7 + rev) start(secondary);
        m.index = index;
    }
    bool advance(Time now, bool retro, Time pausedSince) {
        if (!control || now < gridAt) return false;
        // Grid controls become audible on the next simulation step. The
        // camera handoff changes when they arrive within a mixer block.
        const auto frame = motor.frame + 1;
        Time phase = retro ? (frame < 80    ? 20'800
                              : frame < 140 ? 42'000
                                            : 39'000)
                           : (frame < 50    ? 20'000
                              : frame < 90  ? 16'000
                              : frame < 380 ? 40'000
                                            : 42'000);
        float fade = 1;
        if (now >= pausedSince) {
            if (now >= pausedSince + 9 * retraceTime) return false;
            fade -= float(1 + (now - pausedSince) / retraceTime) / 10;
        } else if (now >= gridAt + frame * retraceTime + phase)
            update(*control, now >= goAt + retraceTime + phase);
        for (auto& voice : voices) voice.advance(motor.pitch, motor.volume * fade);
        return true;
    }
    int next() {
        int sample = 0;
        for (auto& voice : voices) sample += voice.next();
        return sample;
    }
};

// Rank chimes share the menu bell. Cache a phrase only when that place
// is reached, so repeated overtakes do not allocate on the mixer path.
struct RankChimes {
    struct Cue {
        std::array<std::uint8_t, 26> notes;
        float gain;
        std::array<Mix, 12> cache;
        Cue(const Archive& a, unsigned id) : gain(fraction(byte(a.record(0, id), 20))) {
            const auto seq = slice(CupSound::sequence(a, id), 0, notes.size());
            std::copy(seq.begin(), seq.end(), notes.begin());
        }
    };
    Cue up, down;
    std::array<std::uint8_t, 20> data;
    Wave bell;
    unsigned previous = 0, queued = 0, place = 0;
    explicit RankChimes(const Archive& a) : RankChimes(a, Bell(a)) {}
    RankChimes(const Archive& a, Bell instrument) : up(a, 229), down(a, 230), bell(std::move(instrument.wave)) {
        const auto setup = slice(instrument.data, 0, data.size());
        std::copy(setup.begin(), setup.end(), data.begin());
    }
    const Mix* update(bool racing) {
        auto old = std::exchange(previous, queued);
        if (!racing || !old || !queued || old == queued) return nullptr;
        auto& cue = queued < old ? up : down;
        auto& sound = cue.cache[queued - 1];
        if (sound.empty())
            sound = Sequence(cue.notes, data, bell, cue.gain).render(0, 0, nullptr, nullptr, 12 - queued);
        return &sound;
    }
};

// Pan gains of a track pan from 0 (left) through 64 (center) to 127 (right).
std::pair<int, int> panGains(int pan) {
    const int index = std::clamp(128 - int(std::round(128.f * float(pan - 64) / 63)), 0, 256);
    return {int(std::sqrt(float(index)) * 2048), int(std::sqrt(float(256 - index)) * 2048)};
}

// The race UI instruments used here start at full level and hold it (attack and sustain 127),
// sit at the center and play at their recorded pitch at key 60.
View raceInstrument(const SoundFile& bank, unsigned program, unsigned key) {
    const auto instrument = bankInstrument(bank.data("RBNK"), program, key);
    require(byte(instrument, 4) == 127 && byte(instrument, 6) == 127 && byte(instrument, 14) == 64 &&
                u32(instrument, 16) == 0x3f800000,
            "Unsupported race sound instrument");
    return instrument;
}
Wave raceWave(const SoundFile& bank, View instrument, bool looping) {
    const auto wav = bank.wave(u32(instrument, 0));
    const auto info = tail(section(wav, 16, "INFO"), 8);
    return Wave(wav, 0, 1, u16(info, 4), looping);
}
SoundFile soundBank(const Archive& a, unsigned id) {
    return a.load(u32(a.record(1, u32(a.detail(a.record(0, id)), 4)), 4));
}

// A race UI sound whose notes each play a one-shot wave to its end (note length 0), on up to
// three tracks with their own delay, pan and volume: the item decisions and the battle
// countdown tones. Rendered once.
Mix raceShot(const Archive& a, unsigned id) {
    const auto bank = soundBank(a, id);
    const auto stream = CupSound::commands(a, id);
    const float master = fraction(byte(a.record(0, id), 20));
    struct Track {
        std::size_t position;
        unsigned time = 0, volume = 127, pan = 64, program = 0;
    };
    std::vector<Track> tracks{{u32(a.detail(a.record(0, id)), 0)}};
    tracks.reserve(3);
    Mix mix;
    for (std::size_t t = 0; t < tracks.size(); ++t) {
        auto& track = tracks[t];
        auto read = [&] { return byte(stream, track.position++); };
        auto address = [&] {
            const auto value = u32(stream, track.position - 1) & 0xffffff;
            track.position += 3;
            return value;
        };
        for (unsigned command = 0;; ++command) {
            require(command < 16, "Unterminated race sound");
            const auto op = read();
            if (op == 0xff) break;
            if (op < 0x80) {
                const auto velocity = read();
                require(read() == 0, "Race sound notes must end with their wave");
                const auto instrument = raceInstrument(bank, track.program, op);
                const Wave wave = raceWave(bank, instrument, false);
                const int pitch = int(op) - int(byte(instrument, 12));
                require(pitch >= -24 && pitch <= 24, "Unsupported race sound pitch");
                Oscillator osc{unsigned(wave.rate * 65536. / 32000 * std::exp2(pitch / 12.))};
                const int level = int(32767 * ((squared(fraction(velocity)) * fraction(byte(instrument, 13))) *
                                               (squared(fraction(track.volume)) * master)));
                const auto [left, right] = panGains(int(track.pan));
                for (auto at = std::size_t(track.time) * 60000 / (120 * 48 * 3); osc.pos < wave.pcm.size(); ++at) {
                    if (mix.size() < (at + 1) * 2 * blockFrames) mix.resize((at + 1) * 2 * blockFrames);
                    for (unsigned i = 0; i < blockFrames; ++i) {
                        const int sample = clip((osc.next(wave) * level) >> 15);
                        mix[2 * (at * blockFrames + i)] += (sample * left) >> 15;
                        mix[2 * (at * blockFrames + i) + 1] += (sample * right) >> 15;
                    }
                }
                continue;
            }
            switch (op) {
                case 0x88:
                    require(t == 0 && tracks.size() < 3 && read() == tracks.size(), "Unexpected race sound track");
                    tracks.push_back({address()});
                    break;
                case 0x89:
                    track.position = address();
                    break;
                case 0x80:
                    track.time += read();
                    require(track.time < 128, "Unsupported race sound delay");
                    break;
                case 0x81:
                    track.program = read();
                    break;
                case 0xc0:
                    track.pan = read();
                    require(track.pan <= 127, "Invalid race sound pan");
                    break;
                case 0xc1:
                    track.volume = read();
                    require(track.volume <= 127, "Invalid race sound volume");
                    break;
                default:
                    throw std::runtime_error("Unsupported race sound command");
            }
        }
    }
    return mix;
}

// The item roulette loop (SE_RC_ITEM_ROULETTE): one held note of a looping wave whose track
// volume falls to a lower level over its first ticks. Every update that holds it, the race sound
// manager pans it fully left for a single screen (0x807157B8: SetPan -1). A stop releases the
// note at the instrument's rate; a later hold starts a new note while that tail ends.
struct RouletteLoop {
    struct Voice {
        Oscillator osc{0};
        Envelope envelope{};
        Ramp gain;
        unsigned age = 0;
        bool active = false, released = false;
    };
    Wave wave;
    Envelope envelope;
    unsigned increment, target, sweep;
    float level;
    std::array<Voice, 2> voices{};

    RouletteLoop(const Archive& a, unsigned id) : RouletteLoop(a, soundBank(a, id), CupSound::sequence(a, id), id) {}
    RouletteLoop(const Archive& a, const SoundFile& bank, View seq, unsigned id)
        : RouletteLoop(bank, seq, raceInstrument(bank, byte(seq, 1), byte(seq, 7)), fraction(byte(a.record(0, id), 20))) {}
    RouletteLoop(const SoundFile& bank, View seq, View instrument, float master)
        : wave(raceWave(bank, instrument, true)),
          envelope{attackFactor(127), fallRate(byte(instrument, 5)), 0, fallRate(byte(instrument, 7))},
          increment(wave.rate * 65536 / 32000),
          target(byte(seq, 4)),
          sweep(u16(seq, 5)),
          level(squared(fraction(byte(seq, 8))) * fraction(byte(instrument, 13)) * master) {
        // 81 program, a3 c1 volume time (a timed track volume), key velocity 0 (held), ff. The
        // key is the instrument's root.
        require(byte(seq, 0) == 0x81 && u16(seq, 2) == 0xa3c1 && byte(seq, 7) < 128 && byte(seq, 9) == 0 &&
                    byte(seq, 10) == 0xff && target <= 127 && sweep && byte(seq, 7) == byte(instrument, 12),
                "Unsupported roulette sequence");
    }
    void hold() {
        if (std::ranges::any_of(voices, [](const Voice& v) { return v.active && !v.released; })) return;
        auto& voice = *std::ranges::min_element(voices, [](const Voice& x, const Voice& y) {
            if (x.active != y.active) return !x.active;
            return x.gain.level < y.gain.level;
        });
        voice = {Oscillator{increment}, envelope, {}, 0, true, false};
    }
    void release() {
        for (auto& voice : voices) voice.released = true;
    }
    void stop() { voices = {}; }
    void add(std::span<std::int32_t, 2 * blockFrames> output, float scale) {
        for (auto& voice : voices) {
            if (!voice.active) continue;
            const auto tick = ((voice.age + 1) * 120 * 48 * 3 - 1) / 60000;
            const int volume = 127 + (int(target) - 127) * int(std::min(tick, sweep)) / int(sweep);
            const auto goal = int(32767 * (level * squared(fraction(unsigned(volume))) *
                                           voice.envelope.advance(voice.released) * scale));
            if (!voice.age) voice.gain.level = goal;
            voice.gain.target(goal);
            ++voice.age;
            // Fully left: the right channel gets nothing.
            for (unsigned i = 0; i < blockFrames; ++i)
                output[2 * i] += clip((voice.osc.next(wave) * voice.gain.next()) >> 15);
            if (voice.released && !voice.gain.level && !goal) voice = {};
        }
    }
};

// Luigi Circuit uses the same pair of looping crowd samples in all three
// opening shots and on the grid. Each camera cue has its own note velocity.
struct Audience {
    struct Phrase {
        float gain, attack;
        unsigned start, target, duration;
        Phrase(const Archive& a, unsigned id, View instrument) {
            auto command = CupSound::sequence(a, id);
            require(u16(command, 0) == 0x8801 && u32(command, 5) == 0x8101c000, "Missing stereo audience tracks");
            command = tail(command, 9);
            unsigned attackId = byte(instrument, 4);
            if (byte(command, 0) == 0xd0) {
                attackId = byte(command, 1);
                command = tail(command, 2);
            }
            attack = attackFactor(attackId);
            start = target = 127;
            duration = 0;
            if (byte(command, 0) == 0xc1) {
                start = byte(command, 1);
                require(u16(command, 2) == 0xa3c1, "Missing audience crescendo");
                target = byte(command, 4);
                duration = u16(command, 5);
                require(start <= target && target <= 127 && duration, "Bad audience crescendo");
                command = tail(command, 7);
            }
            require(byte(command, 0) == 60 && u16(command, 2) == 0xff, "Invalid audience phrase");
            gain = fraction(byte(a.record(0, id), 20)) * squared(fraction(byte(command, 1))) *
                   fraction(byte(instrument, 13));
        }
        float volume(unsigned age) const {
            if (!duration) return gain;
            const auto ticks = std::min(duration, (age + 1) * 120 * 48 * 3 / 60000);
            return gain * squared(fraction(start + (target - start) * ticks / duration));
        }
    };
    struct Voice {
        Oscillator l{0}, r{0};
        Envelope envelope{};
        Ramp level;
        unsigned age = 0, phrase = 0;
        bool active = false, released = false;
    };
    Wave left, right;
    std::array<Phrase, 4> phrases;
    float release;
    std::array<Voice, 2> voices{};
    Time began = never, resumed = never;
    unsigned current = 0;
    bool enabled = false;
    int zone = 2;
    float from = .01f, to = .4f;
    Time changed = never;

    explicit Audience(const Archive& a)
        : Audience(a, a.load(u32(a.record(1, u32(a.detail(a.record(0, 548)), 4)), 4))) {}
    Audience(const Archive& a, const SoundFile& bank)
        : Audience(a, bank, bankInstrument(bank.data("RBNK"), 1, 60), bankInstrument(bank.data("RBNK"), 0, 60)) {}
    Audience(const Archive& a, const SoundFile& bank, View l, View r)
        : left(bank.wave(u32(l, 0)), 0, 1, 22050),
          right(bank.wave(u32(r, 0)), 0, 1, 22050),
          phrases{{{a, 646, l}, {a, 647, l}, {a, 648, l}, {a, 548, l}}},
          release(fallRate(byte(l, 7))) {
        require(byte(l, 6) == 127 && byte(l, 12) == 60 && u32(l, 16) == 0x3f800000 &&
                    std::equal(l.begin() + 4, l.begin() + 20, slice(r, 4, 16).begin()),
                "Unsupported audience tuning");
    }
    void start(unsigned part) {
        current = part;
        auto& v = voices[part % 2];
        v = {};
        v.phrase = part;
        v.active = true;
        v.l.increment = v.r.increment = left.rate * 65536u / 32000;
        v.envelope = {phrases[part].attack, 0, 0, release};
    }
    void begin(Time when, bool grid) {
        voices = {};
        began = changed = when;
        resumed = never;
        from = .01f;
        to = .4f;
        zone = 2;
        if (enabled) start(grid ? 3 : 0);
    }
    static float progress(Time elapsed) { return float(std::clamp<Time>(elapsed / retraceTime, 0, 120)) / 120; }
    float amplitude(Time now) const { return from + (to - from) * progress(now - changed); }
    void cross(int trigger, Time when) {
        if (!enabled || trigger < 0 || trigger > 3 || trigger == zone || current != 3) return;
        constexpr float levels[] = {0, .2f, .4f, .8f};
        from = amplitude(when);
        zone = trigger;
        to = levels[zone];
        changed = when - retraceTime;
    }
    void resume(Time when, Time duration) {
        if (!enabled || began == never) return;
        began += duration;
        changed += duration;
        resumed = when;
        for (auto& v : voices) v.level = {};
    }
    void add(std::span<std::int32_t, 2 * blockFrames> output, Time now, Time skip, Time paused) {
        if (!enabled || began == never) return;
        auto age = now - began;
        float scale = 1;
        if (current != 3) {
            // A camera cut releases the old track while the next one ramps up.
            const Time cuts[] = {219, 476};
            if (now < skip && current < 2) {
                // The cut releases the old shot before the next note starts.
                const auto cut = cuts[current] * retraceTime;
                if (age >= cut) voices[current % 2].released = true;
                if (age >= cut + 20'000) start(current + 1);
            }
            if (now >= skip + 19 * retraceTime) {
                began = never;
                return;
            }
            scale = progress(age - (age < 11 * retraceTime ? 15'000 : 16'000));
            if (now >= skip) {
                const float fade = 1 - float(1 + (now - skip) / retraceTime) / 20;
                scale *= fade;
                if (current == 2 && now >= skip + retraceTime) scale *= fade + .05f;
            }
        } else {
            const auto phase = age < 20 * retraceTime   ? 16'000
                               : age < 60 * retraceTime ? 20'000
                               : age < 97 * retraceTime ? 16'000
                                                        : 40'000;
            auto time = std::min(now, paused);
            scale = progress(time - began - phase) * amplitude(time - (age < 600 * retraceTime ? phase : 35'000));
            if (now >= paused) {
                if (now >= paused + 9 * retraceTime) return;
                scale *= 1 - float(1 + (now - paused - 2'000) / retraceTime) / 10;
            } else if (now >= resumed)
                scale *= std::min(1.f, float(1 + (now - resumed) / retraceTime) / 10);
        }
        for (auto& v : voices) {
            if (!v.active) continue;
            auto env = v.envelope.advance(v.released);
            if (v.released && !env) {
                v.active = false;
                continue;
            }
            v.level.target(int(32767 * (phrases[v.phrase].volume(v.age) * env * scale)));
            ++v.age;
            for (unsigned i = 0; i < blockFrames; ++i) {
                int volume = v.level.next();
                output[2 * i] += v.l.next(left) * volume >> 15;
                output[2 * i + 1] += v.r.next(right) * volume >> 15;
            }
        }
    }
};

// A stream sound of the bank: its gain and file relative to sound/.
struct StreamEntry {
    float volume{};
    std::string file;
    StreamEntry() = default;
    StreamEntry(const Archive& a, unsigned id) : volume(fraction(byte(a.record(0, id), 20))) {
        auto desc = a.record(3, u32(a.record(0, id), 4));
        auto path = tail(a.info, u32(desc, 16));
        for (std::size_t i = 0; i < 128 && byte(path, i); ++i) file.push_back(char(path[i]));
        require(file.starts_with("strm/") && file.ends_with(".brstm") &&
                    file.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-.", 5) ==
                        std::string::npos &&
                    file.find("..") == std::string::npos && file.size() < 128,
                "Invalid course music name");
    }
};

// Each regular course uses a sound bank entry even if the mod supplies a
// replacement stream. The selected entry still determines the base gain.
// The race plays one stream at a time. The final lap fanfare is a separate
// wave sound between the normal and the fast course stream. A Retro Rewind
// course may split its normal music into numbered streams, which its
// checkpoints select in turn.
struct RaceMusic {
    // Race updates request their sounds this long after the retrace, as the
    // course music start does. A stream stop is heard one mixer block before
    // a sound requested on the same update starts.
    static constexpr Time latency = 40'000;
    static constexpr unsigned fanfareTicks = 1, finishTicks = 32;
    static constexpr unsigned lapSound = 116;

    std::array<StreamEntry, 42> courses, fastCourses;
    std::array<StreamEntry, 6> finishes;
    std::optional<StereoLayer> intro, grid, trialGrid, course, fast, finish;
    // The normal streams after the first, and how many of them the race has reached.
    std::vector<StereoLayer> segments;
    unsigned segment = 0;
    StereoLayer bankLap, finalLap;
    unsigned lapEntry, fastTicks;
    StereoLayer* playing = nullptr;
    float introGain, gridGain, trialGridGain, courseGain{}, fastGain{}, fastPitch = 1;
    bool trial = false, lapPlaying = false, lapReached = false;
    Time skip = never, drive = never, stop = never, change = never, lap = never, rush = never, result = never;

    // The fanfare's wave in a group's RWSD and RWAR, by the sound's entry in that RWSD.
    static View lapWave(const SoundFile& file, unsigned index) {
        auto data = file.data("RWSD");
        auto sound = entry(data, data, index);
        return file.wave(u32(entry(data, tail(data, u32(sound, 20)), 0), 0));
    }
    StereoLayer lapLayer(View wave) const { return StereoLayer(wave, 32000, bankLap.master, false); }
    // The fast stream follows the fanfare by its length rounded to updates, plus two.
    // This gives the measured 234 after the bank's fanfare and 249 after a 131,893
    // sample replacement.
    static unsigned followTicks(const StereoLayer& fanfare) {
        const double ticks = double(fanfare.left.pcm.size()) * double(blockTime) / blockFrames / double(retraceTime);
        return fanfareTicks + unsigned(std::lround(ticks)) + 2;
    }

    explicit RaceMusic(const Archive& a)
        : bankLap(lapWave(a.load(u32(a.record(0, lapSound), 4)), u32(a.detail(a.record(0, lapSound)), 0)), 32000,
                  fraction(byte(a.record(0, lapSound), 20)), false),
          finalLap(bankLap),
          lapEntry(u32(a.detail(a.record(0, lapSound)), 0)),
          fastTicks(followTicks(bankLap)),
          introGain(fraction(byte(a.record(0, 86), 20))),
          gridGain(fraction(byte(a.record(0, 89), 20))),
          trialGridGain(fraction(byte(a.record(0, 90), 20))) {
        constexpr unsigned soundIds[] = {125, 119, 121, 139, 123, 127, 129, 131, 117, 135, 141, 143, 145, 147,
                                         137, 133, 165, 167, 169, 171, 173, 177, 179, 175, 153, 151, 159, 157,
                                         163, 161, 155, 149, 181, 183, 187, 185, 189, 191, 193, 195, 197, 199};
        for (unsigned id = 0; id < courses.size(); ++id) {
            courses[id] = {a, soundIds[id]};
            // The fast version follows each course sound in the bank.
            fastCourses[id] = {a, soundIds[id] + 1};
            const auto& normal = courses[id].file;
            const auto& faster = fastCourses[id].file;
            const auto kind = normal.size() - 7;
            require(faster.size() == normal.size() && faster.compare(0, kind, normal, 0, kind) == 0 &&
                        (normal[kind] | 32) == 'n' && (faster[kind] | 32) == 'f',
                    "Unexpected fast course music");
        }
        // GP first, other places, lower places, Time Trial, ghost won and ghost lost.
        constexpr unsigned finishIds[] = {92, 94, 96, 98, 100, 102};
        for (unsigned i = 0; i < finishes.size(); ++i) finishes[i] = {a, finishIds[i]};
    }
    void start(StereoLayer* track, float pitch = 1) {
        playing = track;
        if (playing) playing->restart(0, pitch);
    }
    void start(std::optional<StereoLayer>& track, float pitch = 1) { start(track ? &*track : nullptr, pitch); }
    // The normal stream the race has reached.
    StereoLayer* normal() {
        if (segment) return &segments[segment - 1];
        return course ? &*course : nullptr;
    }
    // Leave the race music, for a new race or the menus.
    void reset() {
        playing = nullptr;
        segment = 0;
        lapPlaying = lapReached = false;
        skip = drive = stop = change = lap = rush = result = never;
    }
    void shift(Time duration) {
        for (auto* time : {&drive, &stop, &change, &lap, &rush, &result})
            if (*time != never) *time += duration;
    }
    // A checkpoint's flags: 2 enters the final lap music, otherwise 1 moves on to the
    // next normal stream when the course has one.
    void reachCheckpoint(Time when, unsigned flags) {
        if (flags & 2) return reachFinalLap(when);
        if (!(flags & 1) || lapReached || segment >= segments.size()) return;
        ++segment;
        stop = when + latency - blockTime;
        change = when + fanfareTicks * retraceTime + latency;
    }
    // The local player starts the final lap, once per race.
    void reachFinalLap(Time when) {
        if (lapReached) return;
        lapReached = true;
        stop = when + latency - blockTime;
        lap = when + fanfareTicks * retraceTime + latency;
        rush = when + fastTicks * retraceTime + latency;
    }
    void finishRace(Time when) {
        stop = when + latency - blockTime;
        rush = never;
        result = when + finishTicks * retraceTime + latency;
    }
    void add(std::span<std::int16_t> buffer, Time now) {
        if (now >= stop) {
            playing = nullptr;
            stop = never;
        }
        if (now >= drive) {
            if (course) course->master = courseGain;
            start(course);
            drive = never;
        }
        if (now >= change) {
            if (auto* track = normal()) track->master = courseGain;
            start(normal());
            change = never;
        }
        if (now >= rush) {
            // Without a fast version the course stream restarts at a higher pitch.
            auto* track = normal();
            if (fast || !track) {
                start(fast);
            } else {
                track->master = fastGain;
                start(track, fastPitch);
            }
            rush = never;
        }
        if (now >= result) {
            start(finish);
            result = never;
        }
        if (now >= lap) {
            finalLap.restart(0);
            lapPlaying = true;
            lap = never;
        }
        if (lapPlaying) {
            finalLap.add(buffer, 1);
            lapPlaying = finalLap.l.pos != finalLap.left.pcm.size();
        }
        if (!playing) return;
        float fade = 1;
        if (now >= skip) {
            auto step = 1 + (now - skip) / retraceTime;
            if (now >= skip + 19 * retraceTime - blockTime) {
                playing = nullptr;
                return;
            }
            fade -= float(step) * .05f;
        }
        playing->add(buffer, fade);
        if (playing->l.pos == playing->left.pcm.size()) playing = nullptr;
    }
};

enum class Source { title, options, single, multi, created, returned };
enum class Page { licenses, prompt, top, picker, guest, notice, settings, options, single, mode };

struct Transition {
    Source target = Source::title;
    Time fade = never;
    Time fadeOffset = 0;
    Time begin = never;
    Time changeQueue = never;
    Time restoreQueue = never;
    Time started = never;
    bool buffered = false;

    void leaveTitle(Source next, Time when, Time cost) {
        target = next;
        fade = when;
        fadeOffset = cost;
        begin = when + (next == Source::single ? 95 : next == Source::multi ? 29 : 27) * retraceTime;
        changeQueue = when + 22 * retraceTime + 35'000 - 2 * blockTime;
        restoreQueue = next == Source::options ? never : when + 27 * retraceTime + 20'000 - 2 * blockTime;
    }

    void leaveOptions(Source next, Time when, Time cost) {
        target = next;
        fade = when;
        fadeOffset = cost;
        begin = when + 27 * retraceTime;
        restoreQueue = when + 25 * retraceTime + 20'000 - 2 * blockTime;
    }
};

float smallPulse(Time elapsed) {
    if (elapsed < 2 * retraceTime || elapsed >= 10 * retraceTime) return 1;
    return 1.f - float(elapsed / retraceTime - 1) / 1000;
}

}  // namespace

struct MenuAudio::Impl {
    Music music;
    Selection selection;
    DriverVoices voices;
    CupSound cup;
    Engine engine;
    RaceMusic race;
    RankChimes chimes;
    RouletteLoop roulette;
    Audience audience;
    int zone = -1, queuedZone = -1;
    std::array<Countdown, 4> signals;
    Mix pauseOn, pauseOff, quitGame;
    Time pauseAt = never, resumeAt = never;
    bool paused = false;
    Time nextTone = never;
    unsigned tones = 0;
    std::optional<StereoLayer> options;
    float optionsVolume;
    bool existing;
    Page page = Page::licenses;
    Source source = Source::title;
    Transition transition;
    Time now = 0;
    Time optionDown = never, optionUp = never;
    Time modeAt = never;
    Time classAt = never, driverAt = never, vehicleAt = never, gearAt = never, driftAt = never;
    Time cupAt = never, startAt = never;
    Time cupDismiss = never, cupsBack = never;
    Time helpDown = never, helpOpen = never, helpClose = never, preferencesBack = never;
    bool showingHelp = false, cupDialog = false;
    bool preferences = false;
    std::array<Time, 2> confirmationEnds{};
    unsigned confirmBlocks = 0;
    Mix focusRelease;
    std::span<const std::int32_t>* focusSound = nullptr;
    Time voiceAt = never;
    bool kartVoice = false;
    bool trial = false, subpage = false;
    const Mix* deferred = nullptr;
    Time playAt = never;
    Mix confirm, hover, cancel, next, tab, departure, popup, popdown;
    std::array<Mix, 2> interruptedTabs;
    std::span<const std::int32_t>* tabVoice = nullptr;
    std::array<std::span<const std::int32_t>, 8> effects{};
    std::array<std::int16_t, 2 * blockFrames> buffer{}, previous{};
    std::size_t consumed = buffer.size();
    std::array<std::int16_t, 12 * blockFrames> due{};
    MenuCue pending = MenuCue::none;
    // Race music events submitted for the current update, then queued like a cue.
    bool lapSubmitted = false, lapQueued = false, finishSubmitted = false, finishQueued = false;
    unsigned checkpointSubmitted = 0, checkpointQueued = 0;
    // Item roulette and battle clock updates, queued like the race music events. No submission
    // means no race update on that tick.
    Mix itemDecide, itemMiss, countdownHigh, countdownLow;
    std::optional<bool> loopSubmitted, loopQueued;
    RouletteAward awardSubmitted = RouletteAward::none, awardQueued = RouletteAward::none;
    std::optional<unsigned> clockSubmitted, clockQueued, clockPrevious;
    unsigned mixerStart = 0;
    std::int64_t startDelay = 0;

    Impl(const Archive& archive, bool retro, bool idle)
        : music(archive, retro, idle),
          selection(archive),
          voices(archive, retro),
          cup(archive),
          engine(archive),
          race(archive),
          chimes(archive),
          roulette(archive, 226),
          audience(archive),
          signals{{{archive, 214}, {archive, 214}, {archive, 214}, {archive, 215}}},
          optionsVolume(fraction(byte(archive.record(0, 83), 20))),
          existing(retro) {
        Bell instrument(archive);
        confirm = instrument.render(archive, 8, 0, nullptr, &confirmBlocks);
        hover = instrument.render(archive, 7, 0, &focusRelease);
        cancel = instrument.render(archive, 6);
        next = instrument.render(archive, 5);
        tab = instrument.render(archive, 13);
        for (unsigned i = 0; i < 2; ++i) interruptedTabs[i] = instrument.render(archive, 13, i + 5);
        departure = instrument.render(archive, 208);
        pauseOn = instrument.render(archive, 211);
        pauseOff = instrument.render(archive, 212);
        quitGame = instrument.render(archive, 213);
        popup = instrument.popup(archive, 30);
        popdown = instrument.popup(archive, 31);
        itemDecide = raceShot(archive, 227);
        itemMiss = raceShot(archive, 228);
        countdownHigh = raceShot(archive, 235);
        countdownLow = raceShot(archive, 236);
    }
    // Leave the race's item and battle clock sounds, for a new race or the menus.
    void resetRaceCues() {
        roulette.stop();
        clockPrevious.reset();
    }
    // The race sound manager takes the roulette hold and the decision sound from the item
    // update, and the countdown tone from the battle clock, on the update they occur.
    void raceCues() {
        if (loopQueued) {
            if (*loopQueued)
                roulette.hold();
            else
                roulette.release();
        }
        if (awardQueued != RouletteAward::none)
            play(awardQueued == RouletteAward::thunderCloud ? itemMiss : itemDecide);
        if (clockQueued) {
            if (const auto second = battleCountdownSecond(clockPrevious, *clockQueued))
                play(second > 3 ? countdownHigh : countdownLow);
            clockPrevious = clockQueued;
        }
    }
    std::span<const std::int32_t>* play(const Mix& effect) {
        auto slot =
            std::min_element(effects.begin(), effects.end(), [](auto a, auto b) { return a.size() < b.size(); });
        *slot = effect;
        return &*slot;
    }
    void schedule(const Mix& effect, Time when) {
        deferred = &effect;
        playAt = when;
    }

    Time eventCost(MenuCue cue) const {
        switch (cue) {
            case MenuCue::occupied:
            case MenuCue::settings:
            case MenuCue::single:
            case MenuCue::multi:
                return music.retro ? 38'000 : 27'000;
            case MenuCue::move:
                if (page == Page::mode && driftAt != never && !music.retro) return 32'000;
                if (page == Page::top) return music.retro ? 35'000 : 40'000;
                if (page == Page::single) return music.retro ? 28'500 : 24'000;
                if (page == Page::options && now < transition.started + 23 * retraceTime) return 26'000;
                if (page == Page::options || page == Page::settings) return 16'000;
                if (page == Page::picker) return 20'000;
                return 8'000;
            case MenuCue::license:
                return music.retro ? 15'000 : 8'000;
            case MenuCue::modBack:
                return 120'000;
            case MenuCue::modTab:
            case MenuCue::radio:
                return 50'000;
            case MenuCue::modGrid:
            case MenuCue::modExit:
                return 24'000;
            case MenuCue::modEnter:
            case MenuCue::mode:
            case MenuCue::timeTrial:
                return 24'000;
            case MenuCue::engineClass:
                return music.retro ? 34'000 : 21'000;
            case MenuCue::raceIntro:
            case MenuCue::raceGrid:
                return 20'000;
            case MenuCue::pause:
            case MenuCue::resume:
            case MenuCue::pauseMove:
            case MenuCue::pauseAccept:
            case MenuCue::pauseQuit:
            case MenuCue::trialRestart:
            case MenuCue::trialMenu:
            case MenuCue::seriesCourses:
                return 42'000;
            case MenuCue::raceGo:
                return 36'000;
            case MenuCue::driver:
            case MenuCue::vehicle:
                return music.retro ? 35'000 : 24'000;
            case MenuCue::transmission:
            case MenuCue::drift:
            case MenuCue::cup:
                return music.retro ? 28'000 : 22'000;
            case MenuCue::startRace:
                return 31'000;
            default:
                return 8'000;
        }
    }

    void action(MenuCue cue, Time when, Time offset) {
        switch (cue) {
            case MenuCue::none:
                break;
            case MenuCue::title:
                music.trigger(MusicEvent::title);
                music.phase = offset + (music.retro ? (existing ? 12'000 : 10'500) : (existing ? 12'500 : 10'200));
                page = Page::licenses;
                play(confirm);
                break;
            case MenuCue::empty:
                music.trigger(MusicEvent::empty);
                music.phase = offset + 8'000;
                page = Page::prompt;
                play(confirm);
                break;
            case MenuCue::occupied:
                music.trigger(MusicEvent::occupied);
                music.phase = offset + (music.retro ? 36'360 : 42'000);
                page = Page::top;
                play(confirm);
                break;
            case MenuCue::license:
                music.trigger(MusicEvent::license);
                music.phase = offset + (music.retro ? 36'360 : 8'520);
                page = music.retro ? Page::top : Page::prompt;
                play(confirm);
                break;
            case MenuCue::move:
                if (preferences) {
                    if (now < confirmationEnds[0]) break;
                    if (focusSound && !focusSound->empty() && now < confirmationEnds[1] &&
                        focusSound->size() <= hover.size() &&
                        focusSound->data() == hover.data() + (hover.size() - focusSound->size()))
                        *focusSound = std::span<const std::int32_t>(focusRelease)
                                          .subspan(hover.size() - focusSound->size(), 2 * blockFrames);
                    focusSound = play(hover);
                    break;
                }
                // Restoring focus to the first Guest interrupts one of the
                // tab's two voices on the next display step.
                if (tabVoice && tabVoice->size() <= tab.size()) {
                    const auto count = tab.size() - tabVoice->size();
                    const auto blocks = count / (2 * blockFrames);
                    if ((blocks == 5 || blocks == 6) && tabVoice->data() == tab.data() + count) {
                        *tabVoice = std::span<const std::int32_t>(interruptedTabs[blocks - 5]).subspan(count);
                    }
                }
                tabVoice = nullptr;
                play(hover);
                break;
            case MenuCue::back:
                music.trigger(MusicEvent::back);
                music.phase = offset + 4'000;
                play(cancel);
                break;
            case MenuCue::create:
            case MenuCue::settings:
            case MenuCue::options:
                require(options.has_value(), "Options music must be supplied before entering this page");
                page = cue == MenuCue::create     ? Page::picker
                       : cue == MenuCue::settings ? Page::settings
                                                  : Page::options;
                transition.leaveTitle(
                    Source::options, when + (cue == MenuCue::settings ? 0 : 31) * retraceTime,
                    cue == MenuCue::settings ? (music.retro ? 35'000 : 43'000) : (music.retro ? 11'000 : 8'000));
                play(confirm);
                break;
            case MenuCue::guest:
                page = Page::guest;
                optionDown = when + 49 * retraceTime + 8'600;
                optionUp = never;
                play(confirm);
                break;
            case MenuCue::modGrid:
                preferences = true;
                confirmationEnds = {};
                focusSound = play(hover);
                break;
            case MenuCue::modEnter:
                play(confirm);
                break;
            case MenuCue::modTab:
                // The UI player allows two concurrent sequences. Confirm
                // takes priority over a lower-priority focus change.
                confirmationEnds[0] = std::exchange(confirmationEnds[1], now + confirmBlocks * blockTime);
                play(confirm);
                break;
            case MenuCue::modExit:
                preferences = false;
                focusSound = nullptr;
                if (source == Source::single) preferencesBack = when;
                subpage = false;
                play(cancel);
                break;
            case MenuCue::modBack:
                play(cancel);
                break;
            case MenuCue::radio:
                play(tab);
                break;
            case MenuCue::accept:
                if (page == Page::mode && vehicleAt != never) {
                    showingHelp = true;
                    helpOpen = when;
                    helpClose = never;
                    schedule(popup, when + retraceTime + 20'000);
                    break;
                }
                if (page == Page::guest) {
                    page = Page::notice;
                    optionUp = when + 47 * retraceTime + 8'400;
                } else if (page == Page::settings || page == Page::options)
                    subpage = true;
                play(confirm);
                break;
            case MenuCue::tab:
                play(tab);
                tabVoice = play(tab);
                break;
            case MenuCue::finish:
                transition.leaveOptions(Source::created, when, 8'000);
                page = Page::top;
                [[fallthrough]];
            case MenuCue::saved:
                schedule(next, when + retraceTime + 8'000);
                break;
            case MenuCue::single:
            case MenuCue::multi:
                page = Page::single;
                transition.leaveTitle(
                    cue == MenuCue::single && source != Source::returned ? Source::single : Source::multi,
                    when + 31 * retraceTime, music.retro ? 36'300 : 42'300);
                if (transition.target == Source::multi)
                    transition.restoreQueue += source == Source::returned ? 80'000 : 45'000;
                play(departure);
                break;
            case MenuCue::mode:
            case MenuCue::timeTrial:
                page = Page::mode;
                trial = cue == MenuCue::timeTrial;
                modeAt = when;
                play(confirm);
                break;
            case MenuCue::engineClass:
                classAt = when;
                play(confirm);
                break;
            case MenuCue::driver:
                driverAt = when;
                play(confirm);
                voiceAt = when + (music.retro ? 48'000 : 31'000);
                kartVoice = false;
                break;
            case MenuCue::vehicle:
                vehicleAt = when;
                play(confirm);
                voiceAt = when + (music.retro ? 48'000 : 31'000);
                kartVoice = true;
                break;
            case MenuCue::transmission:
                gearAt = when;
                play(confirm);
                break;
            case MenuCue::drift:
                driftAt = when;
                cupsBack = never;
                play(confirm);
                break;
            case MenuCue::cup:
                cup.reset();
                cupAt = when;
                cupDialog = true;
                cupDismiss = never;
                play(confirm);
                break;
            case MenuCue::startRace:
                startAt = when;
                transition.fade = when + 63 * retraceTime;
                transition.fadeOffset = music.retro ? 32'000 : 38'000;
                transition.changeQueue = when + 85 * retraceTime - (music.retro ? 0 : 120'000);
                play(confirm);
                break;
            case MenuCue::pause:
                pauseAt = when + retraceTime + 40'000;
                break;
            case MenuCue::resume:
                resumeAt = when + retraceTime + 40'000;
                break;
            case MenuCue::pauseMove:
                play(hover);
                break;
            case MenuCue::pauseAccept:
                play(confirm);
                break;
            case MenuCue::pauseQuit:
            case MenuCue::trialRestart:
            case MenuCue::trialMenu:
            case MenuCue::seriesCourses:
                play(cue == MenuCue::pauseQuit ? quitGame : confirm);
                race.reset();
                audience.began = never;
                chimes.previous = 0;
                engine.reset();
                resetRaceCues();
                tones = 0;
                pauseAt = resumeAt = never;
                paused = false;
                if (cue == MenuCue::trialRestart) break;
                if (cue == MenuCue::trialMenu) {
                    // The single player section starts 58 ticks after the choice and its page 67 later.
                    transition.target = Source::single;
                    transition.begin = when + 126 * retraceTime;
                    transition.restoreQueue = when + 124 * retraceTime + 20'000 - 2 * blockTime;
                    page = Page::mode;
                    break;
                }
                if (cue == MenuCue::seriesCourses) {
                    // The course page opens with the section, as the main menu does after a quit.
                    // Back from it leaves the series the way Back leaves the modes page.
                    transition.target = Source::single;
                    transition.begin = when + 58 * retraceTime;
                    transition.restoreQueue = when + 56 * retraceTime + 20'000 - 2 * blockTime;
                    page = Page::single;
                    break;
                }
                transition.target = Source::created;
                transition.begin = when + 58 * retraceTime;
                transition.restoreQueue = when + 56 * retraceTime + 20'000 - 2 * blockTime;
                page = Page::top;
                break;
            case MenuCue::raceIntro:
                pauseAt = resumeAt = never;
                paused = false;
                engine.reset();
                resetRaceCues();
                race.reset();
                race.start(race.intro);
                audience.begin(when, false);
                break;
            case MenuCue::skipIntro:
            case MenuCue::introEnd:
                // A natural end takes effect later in the frame than a skip. The
                // references bound the extra delay between 22,136 and 35,301.
                race.skip =
                    when + retraceTime + (music.retro ? 20'000 : 15'000) + (cue == MenuCue::introEnd ? 30'000 : 0);
                break;
            case MenuCue::raceGrid:
                race.reset();
                resetRaceCues();
                engine.reset(when);
                race.start(race.trial ? race.trialGrid : race.grid);
                audience.begin(when, true);
                nextTone = when + 231 * retraceTime + 36'000;
                tones = 3;
                break;
            case MenuCue::raceGo:
                engine.goAt = when;
                signals.back().start();
                race.drive = when + 37 * retraceTime + 40'000;
                break;
            case MenuCue::trialAccept:
                play(confirm);
                break;
            case MenuCue::trialBack:
                schedule(cancel, when + retraceTime + 30'000);
                break;
            case MenuCue::cancel:
                if (showingHelp) {
                    showingHelp = false;
                    helpClose = when;
                    helpDown = when + 12 * retraceTime + 20'000;
                    schedule(next, when + retraceTime + 40'000);
                    break;
                }
                if (cupDialog) {
                    cupDialog = false;
                    cupDismiss = when;
                } else if (page == Page::mode && driftAt != never && cupsBack == never) {
                    cupsBack = when;
                }
                if (subpage)
                    subpage = false;
                else if (page == Page::guest) {
                    optionUp = when + 16 * retraceTime + 30'000;
                    page = Page::picker;
                } else if (page == Page::single) {
                    transition.target = Source::returned;
                    transition.fade = when;
                    transition.fadeOffset = music.retro ? 30'000 : 20'000;
                    transition.begin = when + 28 * retraceTime;
                    transition.changeQueue =
                        when + 22 * retraceTime + (music.retro ? 500'000 : 210'000) - 2 * blockTime;
                    transition.restoreQueue = when + 26 * retraceTime + 12'000 - 2 * blockTime;
                    page = Page::top;
                } else if (page == Page::picker || page == Page::settings || page == Page::options) {
                    transition.leaveOptions(Source::returned, when,
                                            page == Page::picker                    ? 19'000
                                            : page == Page::options && !music.retro ? 20'000
                                                                                    : 15'000);
                    if (page == Page::options && !music.retro) transition.restoreQueue += 15'000;
                    page = page == Page::settings ? Page::top : Page::licenses;
                } else if (page == Page::top || page == Page::prompt) {
                    music.trigger(MusicEvent::empty);
                    music.phase = offset + 11'000 - 20 * retraceTime;
                    page = Page::licenses;
                }
                schedule(cancel, when + retraceTime + (source == Source::single ? 30'000 : 8'000));
                break;
        }
    }

    void soundtrack() {
        auto& change = transition;
        if (now >= change.begin + (change.target == Source::options                                    ? 12'000
                                   : change.target == Source::single || change.target == Source::multi ? 22'000
                                                                                                       : 6'000)) {
            const bool fromOptions = source == Source::options;
            source = change.target;
            change.started = change.begin;
            change.begin = change.fade = never;
            if (source == Source::options) {
                options->restart(0);
                optionDown = optionUp = never;
            } else if (source == Source::single || source == Source::multi) {
                for (unsigned i = 0; i < selection.layers.size(); ++i) selection.layers[i]->restart(i == 0 ? 1 : 0);
                modeAt = classAt = driverAt = vehicleAt = gearAt = driftAt = cupAt = startAt = never;
                cupDismiss = cupsBack = preferencesBack = helpOpen = helpClose = helpDown = never;
                showingHelp = cupDialog = false;
            } else {
                music.restart(source == Source::created ? MusicEvent::created : MusicEvent::returned,
                              change.started +
                                  (page == Page::licenses ? 11'500
                                   : fromOptions          ? (music.retro ? 36'000 : 43'000)
                                                          : (music.retro ? 36'500 : 42'000)) -
                                  (now + 1 - blockTime));
            }
        }
        float fade = 1;
        if (now >= change.fade + 19 * retraceTime - (source == Source::options ? blockTime : 0)) {
            std::fill(buffer.begin(), buffer.end(), 0);
            return;
        }
        auto phase = change.fadeOffset;
        if (source != Source::options && source != Source::single &&
            now >= change.fade + (music.retro ? (phase < 15'000 ? 13 : 14) : 16) * retraceTime)
            phase = 2'000;
        if (!music.retro && source == Source::single && now >= change.fade + 17 * retraceTime) phase = 4'000;
        if (source == Source::options && now >= change.fade + 18 * retraceTime) phase = 4'000;
        if (now >= change.fade + phase) {
            auto step = (now - change.fade - phase) / retraceTime;
            fade = 1.f - .05f * float(step + 1);
        }
        if (source == Source::options) {
            float scale = smallPulse(now - change.started - (page == Page::settings ? 17'000 : 20'000));
            auto rise = optionUp;
            if (page == Page::picker && now >= rise + 5 * retraceTime) rise -= 10'000;
            if (now >= rise)
                scale = .55f + .015f * std::min<Time>(30, 1 + (now - rise) / retraceTime);
            else if (now >= optionDown)
                scale = 1 - .015f * std::min<Time>(30, 1 + (now - optionDown) / retraceTime);
            buffer.fill(0);
            options->add(buffer, scale * fade);
        } else if (source == Source::single || source == Source::multi) {
            const auto elapsed = now - change.started -
                                 (source == Source::multi ? 16'000
                                  : music.retro           ? 28'500
                                                          : 24'000);
            const auto t = elapsed < 0 ? 0 : elapsed / retraceTime;
            float scale = 1.f;
            if (source == Source::multi)
                scale = smallPulse(elapsed);
            else if (t >= 2 && t < 12)
                scale -= float(t - 1) / 3000;
            else if (t >= 12 && t < 41)
                scale -= float(41 - t) / 9000;
            float extra = 0;
            const bool retro = music.retro;
            const auto modeAge = now - modeAt - (retro ? (trial ? 34'000 : 36'000) : 25'000);
            const Time cross = trial ? modeAt : classAt;
            const Time first = (retro || trial) ? 48 : 46;
            const auto crossAge = now - cross - (trial ? (retro ? 34'000 : 25'000) : (retro ? 36'000 : 22'000));
            if (crossAge >= first * retraceTime) {
                const auto step =
                    (now - cross - (trial ? (retro ? 39'000 : 24'000) : (retro ? 38'000 : 24'000))) / retraceTime -
                    first + 1;
                const auto volumeStep =
                    (now - cross - (trial ? (retro ? 34'000 : 21'500) : (retro ? 35'500 : 21'700))) / retraceTime -
                    first + 1;
                const Time hold = retro ? 24 : 20;
                const float part1 = float(std::min(step, hold)) / 30;
                const float part2 = float(std::clamp<Time>(step - hold, 0, 30)) / 30;
                const float mix = part1 + (1 - part1) * part2;
                const float depth = float(std::clamp<Time>(volumeStep - 2, 0, hold - 1)) / 3000;
                const float recovery = float(std::clamp<Time>(volumeStep - hold - 1, 0, 30)) / 30;
                const float level = 1 - depth * (1 - recovery);
                scale = level * (1 - .07f * mix);
                extra = level * mix;
            } else if (modeAge >= 50 * retraceTime && modeAge < 78 * retraceTime) {
                scale -= float(modeAge / retraceTime - 49) / 3000;
            }
            const auto pulse = [&](Time origin, Time start, Time length, Time phase) {
                if (now < origin + phase + start * retraceTime) return 1.f;
                const auto t = (now - origin - phase) / retraceTime - start + 1;
                if (t >= length + 30) return 1.f;
                float value = 1;
                for (Time j = 0; j < std::min(t, length); ++j) value -= 1.f / 3000;
                const float delta = (1 - value) / 30;
                for (Time j = length; j < t; ++j) value += delta;
                return value;
            };
            float level = pulse(driverAt, retro ? 105 : 101, retro ? 19 : 16, retro ? 30'000 : 22'000);
            level *= retro ? pulse(gearAt, 49, 14, 17'000) : pulse(vehicleAt, 51, 14, 20'000);
            level *= pulse(driftAt, 49, 14, retro ? 30'000 : 35'000);
            const auto quickPulse = [&](Time start, Time phase) {
                if (now < start + phase || now >= start + phase + 28 * retraceTime) return 1.f;
                return 1.f - float(1 + (now - start - phase) / retraceTime) / 3000;
            };
            level *= quickPulse(preferencesBack + 45 * retraceTime, 32'000);
            level *= quickPulse(cupDismiss + 24 * retraceTime, 34'000);
            level *= quickPulse(helpClose + 14 * retraceTime, 18'000);
            if (now >= helpOpen + 2 * retraceTime + 32'000) {
                if (now >= helpClose + 13 * retraceTime + 18'000) {
                    const Time t = (now - helpClose - 18'000) / retraceTime - 12;
                    if (t < 10) level *= .4f + .06f * t;
                } else {
                    const Time t = (now - helpOpen - 32'000) / retraceTime - 1;
                    level *= t < 30 ? 1.f - t * .02f : .4f;
                }
            }
            level *= pulse(cupsBack, 18, 14, 19'000);
            float drums = 0;
            const Time drumAge = now - driftAt - (retro ? 32'000 : 38'000);
            if (drumAge >= 76 * retraceTime)
                drums = 1;
            else
                for (Time j = 46; j < drumAge / retraceTime; ++j) drums += 1.f / 30;
            const Time leaving = now - cupsBack - 19'000;
            if (leaving >= 60 * retraceTime)
                drums = 0;
            else if (leaving >= 16 * retraceTime) {
                for (Time j = 15; j < std::min<Time>(30, leaving / retraceTime); ++j) drums -= 1.f / 30;
                const float delta = drums / 30;
                for (Time j = 30; j < leaving / retraceTime; ++j) drums -= delta;
            }
            buffer.fill(0);
            const bool selected = driverAt != never;
            selection.layers[0]->add(buffer, scale * level * fade, selected);
            selection.layers[1]->add(buffer, extra * level * fade, selected);
            selection.layers[2]->add(buffer, drums * level * fade, selected);
            selection.layers[3]->add(buffer, extra * (1 - drums) * level * fade, selected);
        } else
            music.block(buffer, fade);
    }
    void refill() {
        if (deferred && now >= playAt) {
            play(*deferred);
            deferred = nullptr;
        }
        if (now >= helpDown) {
            play(popdown);
            helpDown = never;
        }
        if (tones && now >= nextTone) {
            signals[3 - tones].start();
            --tones;
            nextTone += 60 * retraceTime;
        }
        soundtrack();
        if (!paused && now >= pauseAt) {
            paused = true;
            play(pauseOn);
        }
        if (paused && now >= resumeAt) {
            paused = false;
            play(pauseOff);
            // The stream resumes at its saved sample position. The engine
            // starts a new phrase with the current speed once play resumes.
            if (race.playing) race.playing->gain = {};
            race.finalLap.gain = {};
            audience.resume(resumeAt, resumeAt - pauseAt);
            engine.gridAt += resumeAt - pauseAt;
            engine.motor.index = 42;
            engine.voices = {};
            race.shift(resumeAt - pauseAt);
            pauseAt = resumeAt = never;
        }
        if (!paused) race.add(buffer, now);
        std::array<std::int32_t, 2 * blockFrames> alerts{};
        const float gameScale = paused ? std::max(0.f, 1 - float(1 + (now - pauseAt) / retraceTime) / 10) : 1;
        for (auto& signal : signals) signal.add(alerts, gameScale);
        // A paused game sound holds its place once faded out.
        if (!paused || gameScale > 0) roulette.add(alerts, gameScale);
        audience.add(alerts, now, race.skip, pauseAt);
        if (now >= voiceAt) {
            voices.select(kartVoice);
            voiceAt = never;
        }
        voices.add(buffer);
        const bool playEngine = engine.advance(now, music.retro, pauseAt);
        const bool playCup = now >= cupAt + 22 * retraceTime + 38'000 && now < startAt + 86 * retraceTime - 160'000;
        if (playCup) {
            cup.running = now >= startAt + retraceTime + 32'000;
            cup.advance(now >= startAt || now >= cupDismiss + 22 * retraceTime + 30'000,
                        now >= transition.fade + transition.fadeOffset);
        }
        for (unsigned i = 0; i < blockFrames; ++i) {
            int left = (playCup ? cup.next(i) : 0) + (playEngine ? engine.next() : 0), right = left;
            left += alerts[2 * i];
            right += alerts[2 * i + 1];
            for (auto& effect : effects) {
                if (effect.empty()) continue;
                left += effect[0];
                right += effect[1];
                effect = effect.subspan(2);
            }
            buffer[2 * i] = clip(buffer[2 * i] + left);
            buffer[2 * i + 1] = clip(buffer[2 * i + 1] + right);
        }
        // Streamed pages buffer one extra block. Switching back clears
        // one output block while mixing continues uninterrupted.
        if (now >= transition.changeQueue) {
            transition.buffered = true;
            transition.changeQueue = never;
        }
        if (now >= transition.restoreQueue) {
            transition.buffered = false;
            transition.restoreQueue = never;
            buffer.fill(0);
        }
        if (transition.buffered)
            std::swap(buffer, previous);
        else
            previous = buffer;
        consumed = 0;
    }
};

MenuAudio::MenuAudio(View brsar, bool retro, bool idle) : impl(std::make_unique<Impl>(Archive(brsar), retro, idle)) {}
MenuAudio::~MenuAudio() = default;
MenuAudio::MenuAudio(MenuAudio&&) noexcept = default;
MenuAudio& MenuAudio::operator=(MenuAudio&&) noexcept = default;

void MenuAudio::setExistingLicense(bool present) { impl->existing = present; }

void MenuAudio::setOptionMusic(View brstm) { impl->options = StereoLayer(brstm, impl->optionsVolume); }

void MenuAudio::setRaceMusic(View intro, View grid, View trialGrid) {
    auto& race = impl->race;
    auto opening = StereoLayer(intro, race.introGain);
    auto start = StereoLayer(grid, race.gridGain);
    auto trialStart = StereoLayer(trialGrid, race.trialGridGain);
    race.intro = std::move(opening);
    race.grid = std::move(start);
    race.trialGrid = std::move(trialStart);
}

void MenuAudio::setTimeTrial(bool trial) { impl->race.trial = trial; }

std::string MenuAudio::courseMusicPath(unsigned musicId) const { return impl->race.courses.at(musicId).file; }

void MenuAudio::setCourseMusic(View brstm, unsigned musicId) {
    auto& race = impl->race;
    race.courseGain = race.courses.at(musicId).volume;
    race.course = StereoLayer(brstm, race.courseGain);
}

std::string MenuAudio::fastMusicPath(unsigned musicId) const { return impl->race.fastCourses.at(musicId).file; }

void MenuAudio::setFastMusic(View brstm, unsigned musicId, float pitch) {
    auto& race = impl->race;
    require(std::isfinite(pitch) && pitch >= .5f && pitch <= 2, "Invalid fast music pitch");
    race.fastGain = race.fastCourses.at(musicId).volume;
    race.fastPitch = pitch;
    race.fast.reset();
    if (!brstm.empty()) race.fast = StereoLayer(brstm, race.fastGain);
}

void MenuAudio::setCourseSegments(std::span<const std::vector<std::uint8_t>> brstms) {
    auto& race = impl->race;
    race.segments.clear();
    race.segment = 0;
    for (const auto& brstm : brstms) race.segments.emplace_back(View(brstm), race.courseGain);
}

void MenuAudio::setLapFanfare(View group) {
    auto& race = impl->race;
    if (group.empty()) {
        race.finalLap = race.bankLap;
    } else {
        // A replacement RWSD followed by its RWAR. The sound keeps its entry and gain.
        tag(group, "RWSD");
        const auto size = u32(group, 8);
        race.finalLap = race.lapLayer(RaceMusic::lapWave({slice(group, 0, size), tail(group, size)}, race.lapEntry));
    }
    race.lapPlaying = false;
    race.fastTicks = RaceMusic::followTicks(race.finalLap);
}

void MenuAudio::checkpoint(unsigned flags) { impl->checkpointSubmitted |= flags; }

void MenuAudio::finalLap() { impl->lapSubmitted = true; }

std::string MenuAudio::finishMusicPath(FinishMusic music) const {
    return impl->race.finishes.at(static_cast<unsigned>(music)).file;
}

void MenuAudio::finishRace(View brstm, FinishMusic music) {
    auto& race = impl->race;
    race.finish = StereoLayer(brstm, race.finishes.at(static_cast<unsigned>(music)).volume);
    impl->finishSubmitted = true;
}

void MenuAudio::setAudience(bool enabled) { impl->audience.enabled = enabled; }
void MenuAudio::setAudienceZone(int zone) {
    require(zone >= -1 && zone <= 7, "Invalid audience zone");
    impl->zone = zone;
}
void MenuAudio::setPlace(unsigned place) {
    require(place >= 1 && place <= 12, "Invalid race place");
    impl->chimes.place = place;
}

void MenuAudio::itemRoulette(bool loop, RouletteAward award) {
    impl->loopSubmitted = loop;
    impl->awardSubmitted = award;
}
void MenuAudio::battleClock(unsigned remainingMs) { impl->clockSubmitted = remainingMs; }

unsigned battleCountdownSecond(std::optional<unsigned> previousMs, unsigned remainingMs) {
    for (unsigned second = 10; second >= 1; --second)
        if ((!previousMs || *previousMs > second * 1000) && remainingMs <= second * 1000) return second;
    return 0;
}

void MenuAudio::setEngineClass(unsigned engineClass) {
    require(engineClass <= 3, "Invalid engine class");
    impl->engine.engineClass = std::min(engineClass, 2u);
}
void MenuAudio::setEngine(unsigned vehicleId, float speedRatio, bool accelerate) {
    require(vehicleId < std::size(Engine::vehicles) && std::isfinite(speedRatio), "Invalid engine controls");
    impl->engine.latest = Engine::Input{vehicleId, std::clamp(speedRatio, -2.f, 2.f), accelerate};
}

void MenuAudio::setDriver(unsigned driverId) { impl->voices.id = driverId; }

void MenuAudio::setMixerStart(unsigned tick, unsigned nanoseconds) {
    require(tick > 0 && nanoseconds < 3'000'000, "Invalid mixer timing");
    impl->mixerStart = tick;
    impl->startDelay = std::int64_t(nanoseconds) * blockTime / 3'000'000;
}

std::span<const std::int16_t> MenuAudio::advance(unsigned tick, unsigned titleStart, MenuCue cue) {
    if (!titleStart) return {};
    const bool retro = impl->music.retro;
    const bool idle = impl->music.idle || titleStart == 1258;
    // A standalone title has no live loader. Use the measured startup phase
    // unless the caller has scheduled a more precise origin.
    const unsigned lead = retro && !idle && impl->existing ? 26 : 34;
    require(titleStart >= lead, "Invalid title schedule");
    const unsigned start = impl->mixerStart ? impl->mixerStart : titleStart - lead;
    if (tick <= start) return {};
    const auto defaultDelay = retro ? (idle ? 178'640 : impl->existing ? 2'536 : 178'280) : (idle ? 6'504 : 8'552);
    const auto dmaDelay = impl->mixerStart ? impl->startDelay : defaultDelay;
    const auto now = (tick - start) * retraceTime - dmaDelay;
    const auto previous = now - retraceTime;
    const auto begin = previous / blockTime;
    const auto end = now / blockTime;

    // Menu handlers run during the display step. Their control changes and
    // the queued output together take two mixer blocks to become audible.
    const auto introTick = titleStart - 2;
    // During the late startup window the mod advances the title fade under
    // a black screen. The music is queued two steps before the reveal at 704.
    const auto cueTick = retro && titleStart >= 699 ? std::max(introTick, 702u) : introTick;
    require(cueTick > start, "Music must start after the mixer");
    const auto songTime = (cueTick - start) * retraceTime - dmaDelay + 5000;
    const auto songStart = songTime / blockTime + 2;
    if (impl->checkpointQueued) impl->race.reachCheckpoint(previous, impl->checkpointQueued);
    if (impl->lapQueued) impl->race.reachFinalLap(previous);
    if (impl->finishQueued) impl->race.finishRace(previous);
    const auto cost = impl->eventCost(impl->pending);
    const auto control = (previous + cost) / blockTime;
    const auto eventBlock = control + 2;
    auto target = std::span(impl->due).first((end - begin) * 2 * blockFrames);
    auto out = target;
    for (auto block = begin; block < end; ++block) {
        auto frame = out.first(2 * blockFrames);
        if (block < songStart) {
            std::fill(frame.begin(), frame.end(), 0);
        } else {
            if (block == songStart) {
                impl->music.idle = idle;
                impl->music.trigger(MusicEvent::start);
                impl->music.phase = songTime % blockTime;
                impl->music.skipped = cueTick - introTick;
            }
            impl->now = (block - 1) * blockTime - 1;
            if (block == eventBlock) impl->action(impl->pending, previous, previous - control * blockTime);
            if (block == (previous + 42'000) / blockTime + 2) {
                if (auto sound = impl->chimes.update(!impl->paused && impl->engine.goAt != never)) impl->play(*sound);
                if (!impl->paused) impl->audience.cross(impl->queuedZone, previous);
                impl->raceCues();
            }
            render(frame);
        }
        out = out.subspan(2 * blockFrames);
    }
    auto& engine = impl->engine;
    engine.control = std::exchange(engine.queued, engine.latest);
    impl->chimes.queued = impl->chimes.place;
    impl->queuedZone = std::exchange(impl->zone, -1);
    impl->pending = cue;
    impl->lapQueued = std::exchange(impl->lapSubmitted, false);
    impl->checkpointQueued = std::exchange(impl->checkpointSubmitted, 0u);
    impl->finishQueued = std::exchange(impl->finishSubmitted, false);
    impl->loopQueued = std::exchange(impl->loopSubmitted, std::nullopt);
    impl->awardQueued = std::exchange(impl->awardSubmitted, RouletteAward::none);
    impl->clockQueued = std::exchange(impl->clockSubmitted, std::nullopt);
    return target;
}

void MenuAudio::confirmTitle() {
    impl->music.trigger(MusicEvent::title);
    accept();
}
void MenuAudio::confirmLicense() {
    impl->music.trigger(MusicEvent::license);
    accept();
}
void MenuAudio::move() { impl->play(impl->hover); }
void MenuAudio::back() {
    impl->music.trigger(MusicEvent::back);
    impl->play(impl->cancel);
}
void MenuAudio::accept() { impl->play(impl->confirm); }
void MenuAudio::render(std::span<std::int16_t> output) {
    require(output.size() % 2 == 0, "Expected complete stereo frames");
    while (!output.empty()) {
        if (impl->consumed == impl->buffer.size()) impl->refill();
        auto n = std::min(output.size(), impl->buffer.size() - impl->consumed);
        std::copy_n(impl->buffer.data() + impl->consumed, n, output.data());
        impl->consumed += n;
        output = output.subspan(n);
    }
}

Pcm startupAudio(View brsar, bool retro) {
    const std::size_t music = (retro ? 135 : 179) * blockFrames;
    const std::size_t press = (retro ? 1331 : 1347) * blockFrames;
    Pcm pcm(2 * (retro ? 129120 : 130752));
    MenuAudio player(brsar, retro);
    player.render(std::span(pcm).subspan(2 * music, 2 * (press - music)));
    player.confirmTitle();
    player.render(std::span(pcm).subspan(2 * press));
    return pcm;
}

Pcm idleStartupAudio(View brsar, bool retro) {
    Pcm pcm(2 * (retro ? 45792 : 45888));
    MenuAudio player(brsar, retro, true);
    player.render(std::span(pcm).subspan(2 * 179 * blockFrames));
    return pcm;
}

Pcm titleMusic(View brsar, bool retro) {
    Music music(Archive(brsar), retro, false);
    Pcm pcm((music.left.pcm.size() + 2) * 2);
    std::array<std::int16_t, 2 * blockFrames> block{};
    for (std::size_t i = 0; i < pcm.size(); i += block.size()) {
        music.block(block);
        std::copy_n(block.data(), std::min(block.size(), pcm.size() - i), pcm.data() + i);
    }
    return pcm;
}
Pcm titleConfirm(View brsar) {
    Archive archive(brsar);
    const auto effect = Bell(archive).render(archive, 8);
    Pcm clipStereo;
    clipStereo.reserve(effect.size());
    for (int sample : effect) clipStereo.push_back(clip(sample));
    return clipStereo;
}
}  // namespace native
