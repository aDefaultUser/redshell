#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "archive.hpp"

namespace native::portrait {
struct Vertex {
    float x{}, y{}, z{};       // Orthographic clip position, depth from 0 through 1
    float r{}, g{}, b{}, a{};  // Lighting in linear unit values
    float u{}, v{};            // Diffuse texture coordinates
    float s{}, t{};            // First light texture coordinates
    float p{}, q{};            // Second light texture coordinates
};
// The portrait camera is orthographic and produces two samples along
// each dimension of the final icon. A normal map provides each light's UV.
inline Vertex projectVertex(unsigned size, const std::array<float, 12>& transform,
                            const std::array<float, 9>& normalMatrix, const std::array<float, 3>& position,
                            const std::array<float, 3>& normal, float u, float v, float brightness,
                            bool accessory = false) {
    using Vec = std::array<float, 3>;
    auto dot = [](const Vec& a, const Vec& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
    auto unit = [&](Vec vec) {
        const float length = std::sqrt(dot(vec, vec));
        if (length > 0)
            for (auto& c : vec) c /= length;
        return vec;
    };
    auto row = [&](unsigned i) { return Vec{transform[4 * i], transform[4 * i + 1], transform[4 * i + 2]}; };
    Vec eye{}, litNormal{}, lookup{};
    for (unsigned i = 0; i < 3; i++) {
        eye[i] = dot(row(i), position) + transform[4 * i + 3];
        litNormal[i] = dot({normalMatrix[3 * i], normalMatrix[3 * i + 1], normalMatrix[3 * i + 2]}, normal);
        lookup[i] = accessory ? normal[i] : dot(row(i), normal);
    }
    const Vec light = unit({-5395215360.f - eye[0], 4112578048.f - eye[1], 7346995200.f - eye[2]});
    const float diffuse = std::max(0.f, dot(unit(litNormal), light));
    auto lit = [&](float ambient, float direct) {
        return brightness * std::clamp((ambient / 255.f) + (direct / 255.f) * diffuse, 0.f, 1.f);
    };
    const float zoom = size == 96 ? 0.0289351847f : 0.0245098025f;
    const float half = float(size);
    const float x = (zoom * eye[0] * half + half) * (2.f / 640) - 1.f;
    const float y = (zoom * eye[1] * -half + half) * (2.f / 528) - 1.f;
    const float depth = -0.000100010002f * eye[2] - 1.00010002f;
    const float z = (depth * 14092862.f + 16777216.f) / 16777216.f;
    const Vec n = unit(lookup);
    const float s = n[0] * .5f + .5f, t = n[1] * -.5f + .5f;
    return {x, y, z, lit(113, 160), lit(104, 133), lit(94, 96), accessory ? lit(130, 115) : brightness, u, v, s,
            t, s, t};
}

struct HeadPose {
    std::array<float, 12> transform;
    std::array<float, 9> normalMatrix;
};
HeadPose headPose(const Archive& bodyFiles);
enum class Surface { clothing, shirt, accessory };
struct BodyPart {
    Surface surface;
    std::vector<Vertex> triangles;  // Three consecutive vertices per triangle, original winding
};
using Body = std::vector<BodyPart>;
Body bodyGeometry(const Archive& bodyFiles, unsigned size);
}  // namespace native::portrait
