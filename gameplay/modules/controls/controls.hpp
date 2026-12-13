#pragma once

#include <array>
#include <cmath>
#include <cstdint>

namespace port::controls {
using std::int8_t;
using std::int32_t;
using std::uint8_t;
using std::uint16_t;
using std::uint32_t;

// The remote and Classic Controller use independent clocks with common settings.
struct RepeatTimer {
    static constexpr uint32_t repeatFlag = 0x80000000u;
    static constexpr uint32_t period = 40000;
    static constexpr uint32_t half = period / 2;
    uint16_t elapsed = 0;
    uint16_t deadline = 0;

    struct Tick {
        uint32_t total;
        constexpr uint16_t low() const { return static_cast<uint16_t>(total); }
        constexpr bool wrapped() const { return low() >= period; }
        constexpr uint16_t time() const { return wrapped() ? low() - period : low(); }
    };

    constexpr bool due() const { return elapsed >= deadline; }
    constexpr bool needsRebase() const { return elapsed >= half; }
    constexpr void schedule(uint16_t interval) {
        deadline += interval;
        if (needsRebase()) {
            elapsed -= half;
            deadline -= half;
        }
    }

    constexpr uint32_t update(uint32_t held, uint32_t pressed, uint32_t released,
                              uint32_t ticks, uint16_t delay, uint16_t interval) {
        if (pressed || released) {
            elapsed = 0;
            deadline = delay;
            return pressed && interval ? held | repeatFlag : held;
        }
        if (!held) return 0;
        elapsed = Tick{elapsed + ticks}.time();
        if (!due()) return held;
        schedule(interval);
        return held | repeatFlag;
    }
};

struct Filtered {
    float sample;
    float correction;
    float weight;
    bool changed;
};

struct Acceleration {
    float threshold;
    float gain;

    static constexpr float difference(double input, float previous) {
        return static_cast<float>(input - previous);
    }

    static constexpr float magnitude(float delta, float zero = 0) {
        return delta < zero ? -delta : delta;
    }

    constexpr Filtered smooth(float previous, float delta, float absolute, float full = 1) const {
        float weight = full;
        if (!(absolute >= threshold)) {
            weight = static_cast<float>(double(absolute) / threshold);
            weight *= weight;
            weight *= weight;
        }
        weight = static_cast<float>(double(weight) * gain);
        const float correction = static_cast<float>(double(weight) * delta);
        return {previous + correction, correction, weight, true};
    }

    constexpr Filtered deadZone(float previous, float delta) const {
        float excess;
        if (delta < -threshold) excess = delta + threshold;
        else if (delta > threshold) excess = delta - threshold;
        else return {previous, 0, 0, false};
        const float adjustment = static_cast<float>(double(gain) * excess);
        return {previous + adjustment, excess, gain, true};
    }
};

struct Stick {
    float x, y;

    constexpr float squared() const {
        const float xx = x * x, yy = y * y;
        return xx + yy;
    }
    constexpr Stick dividedBy(float radius) const {
        return {static_cast<float>(double(x) / radius), static_cast<float>(double(y) / radius)};
    }
    constexpr Stick radial(float radius, float inner, float outer, float rest = 0) const {
        if (radius <= inner) return {rest, rest};
        if (radius >= outer) return dividedBy(radius);
        const float fraction = static_cast<float>(double(radius - inner) / (outer - inner));
        const float scale = static_cast<float>(double(fraction) / radius);
        return {x * scale, y * scale};
    }
    Stick circle(float inner, float outer) const {
        return radial(static_cast<float>(std::sqrt(double(squared()))), inner, outer);
    }
};

struct Axis {
    enum class Band { dead, scaled, full };
    bool negative;
    uint32_t magnitude;
    Band band;
    static constexpr Axis classify(int32_t raw, int32_t inner, int32_t outer) {
        const uint32_t magnitude = raw < 0 ? 0u - uint32_t(raw) : uint32_t(raw);
        const int32_t distance = static_cast<int32_t>(magnitude);
        return {raw < 0, magnitude, distance <= inner ? Band::dead :
                                  distance >= outer ? Band::full : Band::scaled};
    }

    static constexpr float scale(float distance, float span) {
        return static_cast<float>(double(distance) / span);
    }

    static constexpr float clamp(int32_t raw, int32_t inner, int32_t outer) {
        const Axis axis = classify(raw, inner, outer);
        float value = axis.band == Band::dead ? 0.0f : 1.0f;
        if (axis.band == Band::scaled) {
            const auto distance = static_cast<int32_t>(axis.magnitude - uint32_t(inner));
            const auto width = static_cast<int32_t>(uint32_t(outer) - uint32_t(inner));
            value = scale(static_cast<float>(distance), static_cast<float>(width));
        }
        return axis.negative ? -value : value;
    }
};

inline Stick cross(int32_t x, int32_t y, int32_t inner, int32_t outer) {
    const Stick axes{Axis::clamp(x, inner, outer), Axis::clamp(y, inner, outer)};
    const float lengthSquared = axes.squared();
    return lengthSquared > 1 ? axes.dividedBy(static_cast<float>(std::sqrt(double(lengthSquared)))) : axes;
}

enum class Format { spec0, spec1, spec2 };
struct Pad {
    uint16_t buttons = 0;
    std::array<int8_t, 4> axes{};
    std::array<uint8_t, 2> triggers{};
    std::array<uint8_t, 2> pressure{};
    bool awaitingOrigin = false;
};

// Reports and destinations may overlap. Readers supply a fresh word for each field.
constexpr uint16_t unpackLegacy(Format format, auto read, auto publish) {
    constexpr unsigned spec0[] = {19, 21, 24, 16, 20};
    constexpr unsigned spec1[] = {23, 24, 21, 20, 25};
    const auto bits = format == Format::spec0 ? spec0 : spec1;
    uint16_t buttons = 0;
    for (unsigned i = 0; i < 5; ++i) {
        buttons |= ((read() >> bits[i]) & 1u) << (8 + i);
        publish(buttons);
    }
    return buttons;
}

constexpr uint8_t legacyAxis(uint32_t word, unsigned index) {
    constexpr unsigned shifts[] = {16, 24, 0, 8};
    return static_cast<uint8_t>(word >> shifts[index]);
}

inline constexpr uint8_t triggerThreshold = 0xaa;
constexpr uint16_t triggerButtons(uint8_t left, uint8_t right) {
    return (left >= triggerThreshold ? 0x40 : 0) | (right >= triggerThreshold ? 0x20 : 0);
}

// Report pairs are C-stick, triggers and pressure. A nibble occupies the upper four bits.
constexpr void unpackAnalog(unsigned mode, auto read, auto publish) {
    if (mode == 4) {
        publish(0, static_cast<uint8_t>(read() >> 24));
        const auto y = static_cast<uint8_t>(read() >> 16);
        publish(2, 0);
        publish(1, y);
        publish(3, 0);
        publish(4, static_cast<uint8_t>(read() >> 8));
        publish(5, static_cast<uint8_t>(read()));
        return;
    }
    unsigned remaining = 32;
    for (unsigned pair = 0; pair < 3; ++pair) {
        const unsigned width = mode == 3 || pair == (mode < 3 ? mode : 0) ? 8 : 4;
        for (unsigned i = 0; i < 2; ++i) {
            uint8_t value = 0;
            if (remaining) {
                remaining -= width;
                value = static_cast<uint8_t>((read() >> remaining) << (8 - width));
            }
            publish(pair * 2 + i, value);
        }
    }
}

constexpr bool needsOrigin(uint32_t type, uint16_t buttons) {
    return (type & 0xffff0000u) == 0x09000000u && !(buttons & 0x80);
}

constexpr uint32_t saturateAxis(uint8_t sample, uint8_t neutral) {
    const int offset = static_cast<int8_t>(neutral);
    const int difference = static_cast<int8_t>(sample) - offset;
    if (difference < -128) return static_cast<uint32_t>(offset - 128);
    if (difference > 127) return static_cast<uint32_t>(offset + 127);
    return sample;
}

constexpr uint8_t trigger(uint8_t sample, uint8_t neutral) {
    return sample < neutral ? 0 : sample - neutral;
}

struct Report {
    uint32_t digital;
    uint32_t analog;

    constexpr Pad decode(Format format, unsigned mode = 0, uint32_t type = 0, const Pad& origin = {}) const {
        Pad result;
        if (format != Format::spec2) {
            result.buttons = unpackLegacy(format, [&] { return digital; }, [](auto) {});
            for (unsigned i = 0; i < 4; ++i)
                result.axes[i] = static_cast<int8_t>(legacyAxis(analog, i) - 128);
            result.triggers = {static_cast<uint8_t>(digital >> 8), static_cast<uint8_t>(digital)};
            result.buttons |= triggerButtons(result.triggers[0], result.triggers[1]);
            return result;
        }
        result.buttons = (digital >> 16) & 0x3fffu;
        std::array<uint8_t, 8> fields{static_cast<uint8_t>(digital >> 8), static_cast<uint8_t>(digital)};
        unpackAnalog(mode, [&] { return analog; }, [&](unsigned i, uint8_t value) { fields[i + 2] = value; });
        result.awaitingOrigin = needsOrigin(type, result.buttons);
        for (unsigned i = 0; i < 2; ++i) {
            result.pressure[i] = fields[6 + i];
            result.triggers[i] = result.awaitingOrigin ? fields[4 + i] : trigger(fields[4 + i], origin.triggers[i]);
        }
        if (!result.awaitingOrigin)
            for (unsigned i = 0; i < 4; ++i) {
                const auto sample = static_cast<uint8_t>(fields[i] - 128);
                result.axes[i] = static_cast<int8_t>(saturateAxis(sample, origin.axes[i]) - origin.axes[i]);
            }
        return result;
    }
};
} // namespace port::controls
