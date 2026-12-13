#include "portrait_light.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <vector>

namespace native {
namespace {
using Triple = std::array<int, 3>;
using View = std::span<const std::uint8_t>;

void require(bool condition) {
    if (!condition) throw std::runtime_error("Invalid portrait light resource");
}

unsigned half(View data, unsigned offset) {
    return (unsigned(data[offset]) << 8) | data[offset + 1];
}

std::uint32_t word(View data, unsigned offset) {
    return (half(data, offset) << 16) | half(data, offset + 2);
}

float scalar(View data, unsigned offset) {
    const float value = std::bit_cast<float>(word(data, offset));
    require(std::isfinite(value));
    return value;
}

struct Light {
    Triple direction;
    Triple color;
    std::array<int, 64> falloff{};
};

struct Camera {
    double sine, cosine;
};

Camera portraitCamera(PortraitView view) {
    // Camera and target share a height of 138, with the target on the Y axis.
    constexpr std::array<double, 3> eyeX{-75.5, 0., 75.5};
    constexpr double eyeZ = 107.9f;
    const auto index = static_cast<unsigned>(view);
    require(index < eyeX.size());
    const double length = std::hypot(eyeX[index], eyeZ);
    return {eyeX[index] / length, eyeZ / length};
}

Light loadLight(View source, View map, unsigned id, Camera camera) {
    require(word(source, 0) == 0x4c4f424a && word(source, 4) == source.size() &&
            source[8] == 2 && half(source, 0x14) == id);
    const auto type = source[0x12];
    require(type == 0 || type == 2);
    double x = double(scalar(source, 0x18)) - scalar(source, 0x24);
    const double y = double(scalar(source, 0x1c)) - scalar(source, 0x28);
    double z = double(scalar(source, 0x20)) - scalar(source, 0x2c);
    if (type == 0) {
        // Type 2 is already in view coordinates.
        const double oldX = x;
        x = camera.cosine * x - camera.sine * z;
        z = camera.sine * oldX + camera.cosine * z;
    }
    const double length = std::hypot(x, y, z);
    require(length > 0);
    // A 31/64 direction scale with ten fractional bits.
    Light light;
    light.direction = {int(496 * x / length), int(496 * y / length), int(496 * z / length)};
    const float intensity = scalar(source, 0x30);
    const float gain = std::min(scalar(map, 0x3c + id * 8), 1.f);
    require(intensity >= 0 && gain >= 0);
    for (int i = 0; i < 3; ++i) {
        const int channel = int(std::min(255.f, source[0x34 + i] * intensity));
        light.color[i] = int(channel * gain);
    }
    const auto curve = map[0x40 + id * 8];
    require(curve == 0 || curve == 3 || curve == 4 || curve == 5);
    const int power = curve == 0 ? 1 : 1 << (curve - 2);
    // The positive half of a wrapping row steepens with the selected curve.
    // Its two endpoint texels stay fully lit even on the steepest curve.
    for (int i = 1; i < 30; ++i)
        light.falloff[i] = int(255 * std::pow((i - 1) / 30., power));
    light.falloff[30] = light.falloff[31] = 255;
    return light;
}

// Filtered coordinates and final color samples each round ties to even.
constexpr int rounded(int value, unsigned shift) {
    const int integer = value >> shift;
    const int remainder = value - (integer << shift);
    const int midpoint = 1 << (shift - 1);
    return integer + int(remainder > midpoint || (remainder == midpoint && (integer & 1)));
}

using Normals = std::array<Triple, 32 * 32>;

Normals normalField() {
    Normals sphere, filtered;
    for (int row = 0; row < 32; ++row) {
        for (int col = 0; col < 32; ++col) {
            const int x = col - 16, y = 16 - row;
            const int radius2 = x * x + y * y;
            const double z = std::sqrt(std::max(0, 256 - radius2));
            const double divisor = std::sqrt(std::max(256, radius2));
            auto encode = [divisor](double n) { return std::clamp(int(127 + 128 * n / divisor), 0, 255); };
            sphere[row * 32 + col] = {encode(x), encode(y), encode(z)};
        }
    }
    // Sampling the repeating normal field over (0,-0.99) to (0.99,0)
    // shifts each pixel left and down by one percent of its center offset.
    for (int row = 0; row < 32; ++row) {
        for (int col = 0; col < 32; ++col) {
            const int left = (256 * (2 * col + 1) + 100) / 200;
            const int down = (256 * (63 - 2 * row) + 100) / 200;
            for (int k = 0; k < 3; ++k) {
                auto line = [&](int y) {
                    const int start = (y & 31) * 32;
                    return sphere[start + col][k] * (256 - left) + sphere[start + ((col + 31) & 31)][k] * left;
                };
                filtered[row * 32 + col][k] = rounded(line(row) * (256 - down) + line(row + 1) * down, 16) - 128;
            }
        }
    }
    return filtered;
}

int contribution(const Light& light, const Triple& normal) {
    int dot = 0;
    for (int i = 0; i < 3; ++i) dot += normal[i] * light.direction[i];
    const int position = rounded(dot, 3) - 128;
    const int index = position >> 8;
    const int blend = position & 255;
    const int a = light.falloff[index & 63], b = light.falloff[(index + 1) & 63];
    const int value = rounded(a * (256 - blend) + b * blend, 8);
    return value + (value >> 7);
}

Texture environment(View sources, View map, const Normals& normals, Camera camera) {
    require(word(map, 0) == 0x4c544558 && word(map, 4) == map.size() && half(map, 0x10) == 32);
    const unsigned mask = half(map, 0x3a);
    std::vector<Light> lights;
    for (unsigned id = 0; id < 16; ++id) {
        if (!(mask & (1u << id))) continue;
        const auto source = sources.subspan(0x28 + 0x50 * id, 0x50);
        if ((half(source, 0x16) & 0x21) == 0x21) lights.push_back(loadLight(source, map, id, camera));
    }

    Texture image{32, 32, Bytes(32 * 32 * 4, 255)};
    for (unsigned pixel = 0; pixel < normals.size(); ++pixel) {
        Triple rgb{};
        for (const auto& light : lights) {
            const int weight = contribution(light, normals[pixel]);
            for (int k = 0; k < 3; ++k) rgb[k] += (weight * light.color[k] + 128) >> 8;
        }
        for (int k = 0; k < 3; ++k) image.rgba[pixel * 4 + k] = std::min(rgb[k], 255);
    }
    return image;
}
}  // namespace

PortraitLight portraitLight(const Archive& bodyFiles, PortraitView view) {
    const View sources = bodyFiles.at("mii_capture.blight");
    const View maps = bodyFiles.at("mii_capture.blmap");
    require(sources.size() >= 0x28 + 16 * 0x50 && word(sources, 0) == 0x4c474854 &&
            word(sources, 4) == sources.size() && sources[8] == 2 && half(sources, 16) == 16);
    require(maps.size() == 0x20 + 2 * 0x13c && word(maps, 0) == 0x4c4d4150 &&
            word(maps, 4) == maps.size() && half(maps, 16) == 2);
    const auto normals = normalField();
    const auto camera = portraitCamera(view);
    return {environment(sources, maps.subspan(0x20, 0x13c), normals, camera),
            environment(sources, maps.subspan(0x15c, 0x13c), normals, camera)};
}

PortraitLight portraitLight(const std::filesystem::path& files, PortraitView view) {
    return portraitLight(loadArchive(files / "Scene/Model/MiiBody.szs"), view);
}
}  // namespace native
