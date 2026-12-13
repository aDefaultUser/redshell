#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <numbers>
#include <stdexcept>

#include "course_physics.hpp"

namespace native::course::math {
using BytesView = std::span<const std::uint8_t>;

inline std::uint16_t half(BytesView bytes, std::size_t start) {
    if (start >= bytes.size() || bytes.size() - start < 2) throw std::invalid_argument("Truncated course data");
    return std::uint16_t((bytes[start] << 8) | bytes[start + 1]);
}
inline std::uint32_t word(BytesView bytes, std::size_t start) {
    return (std::uint32_t(half(bytes, start)) << 16) | half(bytes, start + 2);
}
inline float scalar(BytesView bytes, std::size_t start) { return std::bit_cast<float>(word(bytes, start)); }
inline Position3 vector(BytesView bytes, std::size_t start) {
    return {scalar(bytes, start), scalar(bytes, start + 4), scalar(bytes, start + 8)};
}

inline Position3 operator+(Position3 a, Position3 b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
inline Position3 operator-(Position3 a, Position3 b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
inline Position3 operator*(Position3 a, float factor) { return {a[0] * factor, a[1] * factor, a[2] * factor}; }

inline float dot(Position3 a, Position3 b) { return (a[0] * b[0] + a[1] * b[1]) + a[2] * b[2]; }

inline float project(Position3 a, Position3 b) { return std::fma(a[0], b[0], a[1] * b[1]) + a[2] * b[2]; }

inline float squared(Position3 a) { return std::fma(a[2], a[2], a[0] * a[0]) + a[1] * a[1]; }

// The original math library takes one Newton step from a measured piecewise
// linear estimate. Coefficients are the hardware measurements documented in
// this project's numerical tests, here arranged as fixed-point [1, 4) bins.
inline float inverseRoot(float value) {
    if (!(value > 0) || !std::isfinite(value)) return 1.f / std::sqrt(value);
    struct Segment {
        unsigned origin, slope;
    };
    static constexpr Segment segments[]{
        {134193152, 1956}, {130191360, 1792}, {126525440, 1648}, {123150336, 1522}, {120033280, 1412},
        {117141504, 1316}, {114450432, 1228}, {111935488, 1150}, {109580288, 1082}, {107368448, 1018},
        {105283584, 962},  {103313408, 910},  {101453824, 862},  {99688448, 818},   {98013184, 778},
        {96419840, 742},   {94889984, 1384},  {92059648, 1267},  {89466880, 1165},  {87080960, 1077},
        {84877312, 999},   {82833408, 930},   {80928768, 869},   {79151104, 814},   {77484032, 764},
        {75919360, 720},   {74444800, 680},   {73054208, 643},   {71737344, 609},   {70490112, 579},
        {69306368, 550},   {68179968, 523},
    };
    int exponent;
    const double unit = std::frexp(double(value), &exponent) * 2;
    --exponent;
    const unsigned sub = static_cast<unsigned>((unit - 1) * 32768);
    const auto segment = segments[(exponent & 1) * 16 + sub / 2048];
    const double estimate = std::ldexp(double(segment.origin - segment.slope * (sub % 2048)), -27 - (exponent >> 1));
    const float squaredEstimate = static_cast<float>(estimate * estimate);
    return static_cast<float>(estimate * .5) * std::fma(-squaredEstimate, value, 3.f);
}

inline float root(float value) { return value > 0 ? value * inverseRoot(value) : 0; }

// The game's trigonometry table stores values and first differences separately
// rounded to six decimal places, with 256 samples per revolution.
inline std::array<float, 2> sinCosIndex(float phase) {
    const float index = std::abs(phase);
    const double start = std::floor(index) * (std::numbers::pi / 128);
    const double end = start + std::numbers::pi / 128;
    const float fraction = index - std::floor(index);
    const auto sample = [](double value) { return static_cast<float>(std::round(value * 1e6) / 1e6); };
    const auto mix = [&](double a, double b) { return sample(a) + fraction * sample(b - a); };
    const float sine = mix(std::sin(start), std::sin(end));
    return {phase < 0 ? -sine : sine, mix(std::cos(start), std::cos(end))};
}

// The angle between two vectors in degrees from the game's 32-step arctangent table. Like
// Atan2FIdx it is odd in the cross product's length, which the inverse root overflows to
// -infinity when the squared length is denormal.
inline float separationAngle(Position3 from, Position3 to) {
    const Position3 side{from[1] * to[2] - from[2] * to[1], from[2] * to[0] - from[0] * to[2],
                        from[0] * to[1] - from[1] * to[0]};
    const float length = root(dot(side, side));
    const float x = dot(from, to);
    if (length == 0 && x == 0) return 0;
    const float y = std::abs(length);
    const float ratio = std::min(y, std::abs(x)) / std::max(y, std::abs(x));
    const float phase = ratio * 32;
    const float index = std::floor(phase);
    const double a = std::atan(index / 32.) * (128 / std::numbers::pi);
    const double b = std::atan((index + 1) / 32.) * (128 / std::numbers::pi);
    const float angle = float(a) + (phase - index) * float(b - a);
    float units = y > std::abs(x) ? 64 - angle : angle;
    if (x < 0) units = 128 - units;
    if (length < 0) units = -units;
    return (units * float(std::numbers::pi / 128)) * float(180 / std::numbers::pi);
}

}  // namespace native::course::math
