#pragma once

#include <numbers>

#include "physics_math.hpp"
#include "skeletal_animation.hpp"

namespace native::rider::ik {
using namespace course::math;
using back::Vector;
using skeletal::cross;
using skeletal::Matrix;
using skeletal::unit;

inline Vector column(const Matrix& m, unsigned i) { return {m[i], m[4 + i], m[8 + i]}; }
inline void setColumn(Matrix& m, unsigned i, const Vector& v) {
    for (unsigned k = 0; k < 3; k++) m[4 * k + i] = v[k];
}

// Rotate the original bend plane to follow the requested wrist or ankle.
inline Vector transport(Vector from, Vector to, Vector v) {
    const float cosine = project(from, to);
    if (cosine <= -1) return v * -1.f;
    const auto axis = cross(from, to);
    const auto parallel = axis * (project(v, axis) / (1 + cosine));
    return (parallel + cross(axis, v)) + v * cosine;
}

inline Vector scaled(Vector v, float before, float after) {
    if (!(before > 0) || before == after) return v;
    return v * root(after / before);
}

// Restore orthogonality around the new segment direction while preserving
// the stretch inherited from the original animation.
inline void align(Matrix& m, Vector direction, Vector normal, float xScale, float zScale) {
    const float xx = squared(direction) * xScale;
    const float yy = squared(column(m, 1));
    const float zz = squared(normal) * zScale;
    const auto x = xScale == 1 ? direction : direction * root(xScale);
    auto y = cross(normal, x);
    y = scaled(y, squared(y), yy);
    auto z = scaled(cross(x, y), xx * yy, zz);
    setColumn(m, 0, x);
    setColumn(m, 1, y);
    setColumn(m, 2, z);
}

inline void reach(Matrix& upper, Matrix& lower, const Matrix& original, const Matrix& target, const Matrix& body,
                  float knee = 0) {
    const auto start = column(upper, 3);
    const auto end = column(original, 3);
    const auto bend = column(lower, 3);
    const auto first = bend - start, second = end - bend;
    const auto oldSpan = end - start, newSpan = column(target, 3) - start;
    const float a2 = project(first, first), b2 = project(second, second);
    const float distance2 = squared(newSpan), distance = root(distance2);
    const float relaxed = root(squared(oldSpan)), extended = root(a2) + root(b2);
    if (!(a2 > 0 && b2 > 0 && distance > 0 && relaxed > 0)) return;
    float stretch = 1;
    if (distance > relaxed) {
        const float flex = .1f * (std::min(distance, extended) - relaxed);
        stretch = (std::max(distance, extended) + flex) / extended;
    }
    const float factor = stretch * stretch;
    const float along = .5f * (1 + (a2 * factor - b2 * factor) / distance2);
    const auto center = start + newSpan * along;
    const float radius = root(std::max(0.f, a2 * factor - distance2 * (along * along)));

    const auto from = oldSpan * (1.f / relaxed), to = newSpan * (1.f / distance);
    auto axis = unit(transport(from, to, first));
    const auto pole = transport(from, to, column(upper, 1));
    const auto weight = std::min(1.f, distance / extended);
    for (unsigned i = 0; i < 3; ++i) axis[i] = std::fma(pole[i] - axis[i], weight, axis[i]);
    axis = unit(axis - to * project(axis, to));
    auto joint = center + axis * radius;
    if (knee != 0) {
        const auto lateral = column(body, 0);
        const auto depth = dot(joint - column(body, 3), lateral);
        if (depth * depth < knee * knee) joint = joint + lateral * (.75f * (knee - depth));
    }
    const auto v = joint - start, w = column(target, 3) - joint;
    const auto normal = column(lower, 2);
    const auto corrected = cross(v, w) + normal;
    if (squared(corrected) == 0) return;
    align(upper, v, column(upper, 2), squared(column(upper, 0)) / a2, 1);
    align(lower, w, corrected, squared(column(lower, 0)) / b2, squared(normal) / squared(corrected));
    setColumn(lower, 3, joint);
}

inline std::array<float, 2> sincos(float angle) {
    float index = std::abs(angle) * float(128 / std::numbers::pi);
    const double a = (unsigned(index) & 255) * (std::numbers::pi / 128);
    const double b = a + std::numbers::pi / 128;
    const float t = index - std::floor(index);
    auto q = [](double x) { return float(std::round(x * 1e6) / 1e6); };
    auto mix = [=](double x, double y) { return std::fma(t, q(y - x), q(x)); };
    const float s = mix(std::sin(a), std::sin(b));
    return {angle < 0 ? -s : s, mix(std::cos(a), std::cos(b))};
}

inline Matrix contact(const Matrix& original, const Matrix& anchor, const Matrix& delta, bool hand, float weight,
                      float twist = 0) {
    // A hand grips the steering wheel along its Y axis. A shoe pivots
    // around the pedal's Z axis. Retain the animated twist around that axis.
    const unsigned primary = hand ? 1 : 2, secondary = hand ? 0 : 1, tertiary = hand ? 2 : 0;
    const auto offset = column(original, 3) - column(anchor, 3);
    const auto angle = (dot(offset, column(anchor, tertiary)) - delta[4 * tertiary + 3]) * (hand ? .025f : .02f);
    const auto [s, c] = sincos(twist + angle);
    const auto p = column(anchor, primary);
    const float len = squared(column(original, primary));
    const float a = squared(column(original, secondary)), b = squared(column(original, tertiary));
    auto fixed = len == 1 ? p : p * root(len);
    auto x = cross(fixed, column(original, tertiary));
    x = scaled(x, squared(x), a);
    auto y = scaled(cross(x, fixed), (len * squared(p)) * a, b);
    Matrix aligned = anchor;
    setColumn(aligned, primary, fixed);
    setColumn(aligned, secondary, x * c - y * s);
    setColumn(aligned, tertiary, y * c + x * s);
    auto result = skeletal::concat(aligned, delta);
    if (weight < 1)
        for (unsigned i = 0; i < 12; i++) result[i] = result[i] * weight + original[i] * (1 - weight);
    return result;
}
inline Matrix inverse(const Matrix& matrix) {
    const auto cofactor = skeletal::normalTransform(matrix, false);
    Matrix result{};
    for (unsigned i = 0; i < 3; i++) {
        const Vector row{cofactor[i], cofactor[3 + i], cofactor[6 + i]};
        for (unsigned j = 0; j < 3; j++) result[4 * i + j] = row[j];
        result[4 * i + 3] = -std::fma(row[2], matrix[11], std::fma(row[1], matrix[7], row[0] * matrix[3]));
    }
    return result;
}

struct Key {
    std::array<float, 4> q{0, 0, 0, 1};
    Vector t{};

    Key() = default;
    explicit Key(const Matrix& m) : t(column(m, 3)) {
        const auto trace = (m[0] + m[5]) + m[10];
        if (trace > 0) {
            const float n = std::sqrt(1 + trace), factor = .5f / n;
            q = {(m[9] - m[6]) * factor, (m[2] - m[8]) * factor, (m[4] - m[1]) * factor, n * .5f};
            return;
        }
        unsigned i = m[5] > m[0] ? 1 : 0;
        if (m[10] > m[5 * i]) i = 2;
        const unsigned j = (i + 1) % 3, k = (i + 2) % 3;
        const float n = std::sqrt(std::max(0.f, 1 + (m[5 * i] - (m[5 * j] + m[5 * k]))));
        if (!n) return;
        const float factor = .5f / n;
        q[i] = n * .5f;
        q[j] = (m[4 * i + j] + m[4 * j + i]) * factor;
        q[k] = (m[4 * i + k] + m[4 * k + i]) * factor;
        q[3] = (m[4 * k + j] - m[4 * j + k]) * factor;
    }

    float squaredLength() const { return std::fma(q[2], q[2], q[0] * q[0]) + std::fma(q[3], q[3], q[1] * q[1]); }
    void normalize() {
        const float n = squaredLength();
        if (n <= 0) return;
        const auto seed = skeletal::reciprocalRootSeed(n);
        const double f = (.5 * seed) * std::fma(-seed * seed, double(n), 3.);
        for (auto& x : q) x *= f;
    }
    void match(const Key& ref) {
        float d = 0;
        for (unsigned i = 0; i < 4; ++i) d += q[i] * ref.q[i];
        if (d < 0)
            for (auto& x : q) x = -x;
    }
    Matrix matrix() const {
        const auto [x, y, z, w] = q;
        const auto norm = squaredLength();
        if (!(norm > 0)) return {1, 0, 0, t[0], 0, 1, 0, t[1], 0, 0, 1, t[2]};
        const float seed = skeletal::reciprocalSeed(norm);
        const float f = 2 * (seed * std::fma(-norm, seed, 2.f));
        const auto zx = std::fma(x, z, y * w), zy = std::fma(y, z, x * w);
        return {std::fma(-(z * z + y * y), f, 1.f),
                std::fma(x, y, -z * w) * f,
                zx * f,
                t[0],
                std::fma(x, y, z * w) * f,
                std::fma(-std::fma(z, z, x * x), f, 1.f),
                std::fma(-x * w, 2.f, zy) * f,
                t[1],
                std::fma(-y * w, 2.f, zx) * f,
                zy * f,
                std::fma(-(x * x + y * y), f, 1.f),
                t[2]};
    }
};

inline Key mix(Key a, Key b, float w) {
    b.match(a);
    for (unsigned j = 0; j < 4; ++j) a.q[j] += (b.q[j] - a.q[j]) * w;
    for (unsigned j = 0; j < 3; ++j) a.t[j] = std::fma(b.t[j] - a.t[j], w, a.t[j]);
    a.normalize();
    return a;
}
}  // namespace native::rider::ik
