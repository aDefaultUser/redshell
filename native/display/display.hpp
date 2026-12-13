#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <optional>

namespace port::display {

using std::uint8_t;
using std::uint16_t;
using std::uint32_t;

enum class Fade : uint32_t { opaque, clear, in, out };

struct Fader {
    Fade state = Fade::opaque;
    uint16_t frame = 0;
    uint16_t duration = 0;
    uint8_t alpha = 255;

    constexpr bool set(Fade target) {
        if (target != Fade::opaque && target != Fade::clear) return false;
        state = target;
        alpha = target == Fade::opaque ? 255 : 0;
        return true;
    }

    constexpr bool begin(Fade direction) {
        const bool fromOpaque = direction == Fade::in && state == Fade::opaque;
        const bool fromClear = direction == Fade::out && state == Fade::clear;
        if (!fromOpaque && !fromClear) return false;
        state = direction;
        frame = 0;
        return true;
    }

    struct Step {
        uint16_t elapsed;
        uint8_t completionMask;
        constexpr bool notify(uint8_t flags) const { return (flags & completionMask) != 0; }
    };

    constexpr std::optional<Step> advance() {
        if (set(state)) return Step{};
        if (state != Fade::in && state != Fade::out) return std::nullopt;
        const bool entering = state == Fade::in;
        const auto current = frame++;
        const auto elapsed = std::min(current, duration);
        const auto progress = duration ? 255u * elapsed / duration : 0u;
        alpha = static_cast<uint8_t>(entering ? 255 - progress : progress);
        // Fade-out holds the last opacity for an additional frame.
        Step step{elapsed, 0};
        if (current > duration + (entering ? 0u : 1u)) {
            state = entering ? Fade::clear : Fade::opaque;
            step.completionMask = entering ? 1 : 2;
        }
        return step;
    }
};

enum class Facing : uint32_t { lookAt, rotation, aim };
enum class Projection : uint32_t { perspective, orthographic };

struct CameraFlags {
    uint32_t bits = 0;
    static constexpr uint32_t validView = 8;
    constexpr uint32_t invalidateView() const { return bits & ~validView; }
    constexpr uint32_t project(Projection mode) const {
        return (bits & ~0xf0u) | (mode == Projection::perspective ? 0x20u : 0x40u);
    }
};

using Vector = std::array<float, 3>;

constexpr uint32_t moveCamera(auto read, auto write, auto flags) {
    for (unsigned i = 0; i < 3; ++i) write(i, read(i));
    return CameraFlags{flags()}.invalidateView();
}

struct Posture {
    Facing mode = Facing::lookAt;
    Vector up{};
    Vector target{};
    Vector angles{};
    float twist = 0;
};

enum class Part { up, target, angles, twist };

struct Orientation {
    Facing mode;
    constexpr bool valid() const { return mode <= Facing::aim; }
    constexpr Part first() const {
        if (mode == Facing::lookAt) return Part::up;
        return mode == Facing::rotation ? Part::angles : Part::target;
    }
    constexpr uint32_t bit() const { return valid() ? 1u << static_cast<uint32_t>(mode) : 0; }
    constexpr uint32_t select(uint32_t flags) const { return (flags & ~7u) | bit(); }

    constexpr bool unchanged(bool selected, auto sameVector, auto sameTwist) const {
        if (!selected || !sameVector(first())) return false;
        if (mode == Facing::lookAt) return sameVector(Part::target);
        if (mode == Facing::aim) return sameTwist();
        return true;
    }
};

struct Perspective {
    double fovY, aspect, nearPlane, farPlane;
    constexpr auto values() const { return std::array{fovY, aspect, nearPlane, farPlane}; }
};

struct Orthographic {
    double top, bottom, left, right, nearPlane, farPlane;
    constexpr auto bounds() const { return std::array{top, bottom, left, right}; }
};

struct Viewport {
    double x, y, width, height;
    constexpr auto bounds() const { return std::array{x, y, width, height}; }
    static constexpr uint32_t pixel(double value) {
        if (value < 0) return 0;
        if (!(value < 0x1p32)) return std::numeric_limits<uint32_t>::max();
        return static_cast<uint32_t>(value);
    }
    constexpr void install(auto writeViewport, auto hasScissor, auto writePixel) const {
        const auto values = bounds();
        writeViewport(*this);
        if (!hasScissor()) return;
        for (unsigned i = 0; i < values.size(); ++i) writePixel(i, values[i]);
    }
    static constexpr void copy(auto requested, auto read, auto write) {
        // Depth endpoints follow the four rectangle components.
        for (unsigned i = 0; i < 6; ++i)
            if (requested(i)) write(i, read(i));
    }
};

struct Camera {
    uint32_t flags = 0;
    Vector position{};
    Posture facing{};
    Projection projection = Projection::perspective;
    Perspective perspective{};
    Orthographic orthographic{};
    Viewport viewport{};
    std::array<uint32_t, 4> scissor{};

    constexpr void move(Vector point) {
        flags = moveCamera([&](auto i) { return point[i]; },
                           [&](auto i, float v) { position[i] = v; }, [&] { return flags; });
    }

    constexpr bool orient(const Posture& value) {
        const Orientation change{value.mode};
        if (!change.valid()) return false;
        auto same = [&](Part part) {
            if (part == Part::up) return facing.up == value.up;
            if (part == Part::angles) return facing.angles == value.angles;
            return facing.target == value.target;
        };
        if (change.unchanged(flags & change.bit(), same, [&] { return value.twist == facing.twist; }))
            return false;
        flags = CameraFlags{change.select(flags)}.invalidateView();
        facing.mode = value.mode;
        if (value.mode == Facing::lookAt) facing.up = value.up;
        if (value.mode == Facing::rotation) facing.angles = value.angles;
        else facing.target = value.target;
        if (value.mode == Facing::aim) facing.twist = value.twist;
        return true;
    }

    constexpr void project(Perspective value) {
        projection = Projection::perspective;
        flags = CameraFlags{flags}.project(projection);
        perspective = value;
        orthographic.nearPlane = value.nearPlane;
        orthographic.farPlane = value.farPlane;
    }
    constexpr void project(Orthographic value) {
        projection = Projection::orthographic;
        flags = CameraFlags{flags}.project(projection);
        orthographic = value;
        perspective.nearPlane = value.nearPlane;
        perspective.farPlane = value.farPlane;
    }
    constexpr void resize(Viewport value) {
        value.install([&](Viewport rect) { viewport = rect; }, [] { return true; },
                      [&](unsigned i, double v) { scissor[i] = Viewport::pixel(v); });
    }
};

}  // namespace port::display
