#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace native::prompt {

struct Layer {
    std::uint8_t alpha = 255;
    float scaleX = 1;
    float scaleY = 1;
};

struct Style {
    Layer base;
    Layer light;
};

struct Position {
    float x, y;
};

// The title root matrix scales in widescreen layout space. Its measured
// coefficients differ by one float step from 608/832 and 1 respectively.
// Clip coordinates use the full 640 by 528 target, cropped to 608 by 456.
constexpr Position project(const Layer& layer, float x, float y, float translationY) {
    constexpr float rootX = 0.7307692766f;
    constexpr float rootY = 1.000000119f;
    const float tx = x * (layer.scaleX * rootX);
    const float ty = y * (layer.scaleY * rootY) + translationY * rootY;
    return {((tx * (1.f / 304)) * 304.f + 304.f) * (2.f / 640) - 1,
            ((ty * (1.f / 228)) * -228.f + 228.f) * (2.f / 528) - 1};
}

namespace detail {
struct Key {
    float frame, value, slope;
};

// Hermite interpolation in the layout's single-precision operation order.
// A linear simplification of the scale curve changes some final glyph positions.
constexpr float sample(float frame, Key start, Key end) {
    if (frame <= start.frame) return start.value;
    if (frame >= end.frame || frame - end.frame > -0.001f) return end.value;
    const float t = frame - start.frame;
    const float inverse = 1.f / (end.frame - start.frame);
    const float quadratic = inverse * (t * t);
    const float normalizedSquare = quadratic * inverse;
    const float cubic = t * normalizedSquare;
    const float normalizedCube = cubic * inverse;
    const float left = 1.f + (2.f * normalizedCube - 3.f * normalizedSquare);
    const float right = -2.f * normalizedCube + 3.f * normalizedSquare;
    const float values = start.value * left + end.value * right;
    const float outgoing = start.slope * (t + (cubic - 2.f * quadratic));
    const float incoming = end.slope * (cubic - quadratic);
    return incoming + (outgoing + values);
}

constexpr std::uint8_t opacity(float value) { return static_cast<std::uint8_t>(std::clamp(value + 0.5f, 0.f, 255.f)); }

constexpr std::uint8_t inherit(std::uint8_t alpha, std::uint8_t parent) {
    return static_cast<std::uint8_t>(alpha * (parent * (1.f / 255.f)));
}

inline Style animate(float elapsed, Layer text) {
    const float phase = std::fmod(std::max(elapsed, 0.f), 30.f);
    const auto fade = opacity(sample(elapsed, {0, 0, 255.f / 9}, {9, 255, 255.f / 9}));
    const auto light = opacity(sample(phase, {0, 192, -18.434927f}, {30, 0, 0}));
    const float scale = sample(phase, {0, 1, 1.f / 60}, {30, 1.5f, 1.f / 60});
    float ancestor = fade * (1.f / 255.f);
    if (text.alpha != 255) ancestor = (ancestor * text.alpha) * (1.f / 255.f);
    text.alpha = inherit(text.alpha, fade);
    return {text, {static_cast<std::uint8_t>(light * ancestor), text.scaleX * scale, text.scaleY * scale}};
}
}  // namespace detail

// The parent fades once while the glow repeats every 30 ticks. The first
// title draw has elapsed = 1, with the screen fader still fully opaque.
inline Style idle(float elapsed) { return detail::animate(elapsed, {}); }

// Only apply the press group when explicitly started by a page. The normal
// title confirmation switches pages without displaying this group.
inline Style pressed(float elapsed, float sincePress) {
    using namespace detail;
    const auto alpha = opacity(sample(sincePress, {0, 255, -145.78349f}, {4, 0, 0}));
    const float x = sample(sincePress, {0, 1, 0.34116238f}, {19, 3.0071635f, 0});
    const float y = sample(sincePress, {0, 1, -0.076945923f}, {5, 0.85100293f, 0});
    return animate(elapsed, {alpha, x, y});
}

}  // namespace native::prompt
