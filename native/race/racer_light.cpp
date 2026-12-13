#include "racer_light.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <span>
#include <stdexcept>

namespace native::race {
namespace {
using View = std::span<const std::uint8_t>;
using Triple = std::array<int, 3>;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string("Racer lighting: ") + message);
}
unsigned half(View data, unsigned offset) {
    require(offset + 2 <= data.size(), "truncated resource");
    return unsigned(data[offset]) << 8 | data[offset + 1];
}
std::uint32_t word(View data, unsigned offset) { return half(data, offset) << 16 | half(data, offset + 2); }
float real(View data, unsigned offset) { return std::bit_cast<float>(word(data, offset)); }

// Filtered coordinates and final color samples each round ties to even.
constexpr int rounded(int value, unsigned shift) {
    const int integer = value >> shift;
    const int remainder = value - (integer << shift);
    const int midpoint = 1 << (shift - 1);
    return integer + int(remainder > midpoint || (remainder == midpoint && (integer & 1)));
}

using Normals = std::array<Triple, 32 * 32>;

// The light maps shade a filtered hemisphere of view-space normals, as in the menu portraits.
const Normals& normalField() {
    static const Normals field = [] {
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
    }();
    return field;
}

int contribution(const std::array<int, 64>& falloff, const Triple& direction, const Triple& normal) {
    int dot = 0;
    for (int i = 0; i < 3; ++i) dot += normal[i] * direction[i];
    const int position = rounded(dot, 3) - 128;
    const int index = position >> 8;
    const int blend = position & 255;
    const int value = rounded(falloff[index & 63] * (256 - blend) + falloff[(index + 1) & 63] * blend, 8);
    return value + (value >> 7);
}

constexpr unsigned lightObject = 0x4c4f424a;

// The header's length is normally the file size. Some course files declare zero instead, which
// leaves the records to set it, or a length that excludes trailing zero padding.
bool validLength(View file, std::size_t records) {
    const std::size_t declared = word(file, 4);
    const std::size_t length = declared ? declared : records;
    return records <= length && length <= file.size() &&
           std::ranges::all_of(file.subspan(length), [](std::uint8_t byte) { return byte == 0; });
}

}  // namespace

void RacerLighting::readLights(View file) {
    require(file.size() >= 0x28 && word(file, 0) == 0x4c474854 && file[8] == 2, "bad light set");
    const unsigned count = half(file, 16), ambientCount = half(file, 18);
    const std::size_t records = 0x28 + 0x50 * count + 8 * ambientCount;
    require(count <= 16 && ambientCount <= 16 && file.size() >= records, "truncated light set");
    require(validLength(file, records), "bad light set");
    sources = {};
    for (unsigned i = 0; i < count; ++i) {
        const auto source = file.subspan(0x28 + 0x50 * i, 0x50);
        auto& s = sources[i];
        s.valid = word(source, 0) == lightObject && word(source, 4) == 0x50;
        if (!s.valid) continue;
        // Type 2 objects stay fixed to the camera. Type 0, the other observed
        // type, is a world direction. Other types are treated as type 0.
        s.type = source[0x12];
        s.world = s.type != 2;
        s.flags = half(source, 0x16);
        const std::array<double, 3> d{double(real(source, 0x18)) - real(source, 0x24),
                                      double(real(source, 0x1c)) - real(source, 0x28),
                                      double(real(source, 0x20)) - real(source, 0x2c)};
        const double length = std::hypot(d[0], d[1], d[2]);
        if (length > 0 && std::isfinite(length))
            for (unsigned k = 0; k < 3; ++k) s.direction[k] = float(d[k] / length);
        const float intensity = real(source, 0x30);
        for (unsigned k = 0; k < 4; ++k) {
            const float scaled = source[0x34 + k] * (k < 3 ? intensity : 1.f);
            s.color[k] = std::uint8_t(scaled > 0 ? std::min(255.f, scaled) : 0.f);
        }
    }
    ambientColor = {0, 0, 0, 255};
    if (ambientCount) std::copy_n(file.data() + 0x28 + 0x50 * count, 4, ambientColor.begin());

    const auto& sun = sources[0];
    if (!sun.valid) notes.push_back("light 0 is missing; racers receive ambient light only");
    else if (sun.type != 0 && sun.type != 2)
        notes.push_back("light 0 has unverified type " + std::to_string(sun.type) + ", treated as a world direction");
    if (sun.valid && sun.direction == std::array<float, 3>{})
        notes.push_back("light 0 has no direction and is not applied");
}

void RacerLighting::readMaps(View file, View lights) {
    require(file.size() >= 0x20 && word(file, 0) == 0x4c4d4150, "bad light map set");
    const unsigned maps = half(file, 16);
    const std::size_t records = 0x20 + 0x13c * std::size_t{maps};
    require(maps >= 2 && file.size() >= records && validLength(file, records), "bad light map set");
    const unsigned count = half(lights, 16);
    std::array<std::vector<MapLight>, 2> result;
    for (unsigned m = 0; m < 2; ++m) {
        const auto record = file.subspan(0x20 + 0x13c * m, 0x13c);
        require(word(record, 0) == 0x4c544558 && half(record, 0x10) == 32, "bad light map");
        const unsigned mask = half(record, 0x3a);
        for (unsigned id = 0; id < 16; ++id) {
            if (!(mask & (1u << id))) continue;
            const auto& s = sources[id];
            const std::string name = "light map " + std::to_string(m) + " light " + std::to_string(id);
            if (id >= count || !s.valid) {
                notes.push_back(name + " is missing and was skipped");
                continue;
            }
            if ((s.flags & 0x21) != 0x21) continue;
            if (s.type != 0 && s.type != 2)
                notes.push_back(name + " has unverified type " + std::to_string(s.type) + ", treated as a world direction");
            const auto source = lights.subspan(0x28 + 0x50 * id, 0x50);
            MapLight entry{id, {}, {}};
            float gain = std::min(real(record, 0x3c + id * 8), 1.f);
            if (!(gain >= 0)) {
                notes.push_back(name + " has an invalid gain, using zero");
                gain = 0;
            }
            const float intensity = real(source, 0x30);
            for (int k = 0; k < 3; ++k) {
                const float channel = source[0x34 + k] * intensity;
                entry.color[k] = int(int(channel > 0 ? std::min(255.f, channel) : 0.f) * gain);
            }
            // The positive half of a wrapping row steepens with the selected curve.
            // The menu portraits verified curves 0, 3, 4 and 5.
            const unsigned curve = record[0x40 + id * 8];
            if (curve != 0 && curve != 3 && curve != 4 && curve != 5)
                notes.push_back(name + " has unverified falloff curve " + std::to_string(curve));
            const double power = curve == 0 || curve > 7 ? 1 : std::ldexp(1., int(curve) - 2);
            for (int i = 1; i < 30; ++i) entry.falloff[i] = int(255 * std::pow((i - 1) / 30., power));
            entry.falloff[30] = entry.falloff[31] = 255;
            result[m].push_back(entry);
        }
    }
    mapLights = std::move(result);
}

RacerLighting::RacerLighting(const Archive& members, const Archive& common) {
    const View defaultLights = common.at("lightset/default.blight"), defaultMaps = common.at("lightset/default.blmap");
    View lights = defaultLights;
    if (const auto local = members.find("posteffect/posteffect.blight"); local != members.end()) {
        try {
            readLights(local->second);
            lights = local->second;
        } catch (const std::exception& e) {
            notes.push_back(std::string("course light set skipped (") + e.what() + ")");
            readLights(defaultLights);
        }
    } else {
        readLights(defaultLights);
    }
    if (const auto local = members.find("posteffect/posteffect.blmap"); local != members.end()) {
        try {
            readMaps(local->second, lights);
        } catch (const std::exception& e) {
            notes.push_back(std::string("course light maps skipped (") + e.what() + ")");
            readMaps(defaultMaps, lights);
        }
    } else {
        readMaps(defaultMaps, lights);
    }
    for (auto& image : images) image = {32, 32, Bytes(32 * 32 * 4, 255)};
}

void RacerLighting::update(const std::array<float, 12>& view) {
    std::array<Triple, 16> directions{};
    for (unsigned i = 0; i < sources.size(); ++i) {
        const auto& s = sources[i];
        std::array<double, 3> v{s.direction[0], s.direction[1], s.direction[2]};
        if (s.world)
            for (unsigned row = 0; row < 3; ++row)
                v[row] = double(view[4 * row]) * s.direction[0] + double(view[4 * row + 1]) * s.direction[1] +
                         double(view[4 * row + 2]) * s.direction[2];
        const double length = std::hypot(v[0], v[1], v[2]);
        if (!(length > 0)) continue;
        if (i == 0)
            for (unsigned k = 0; k < 3; ++k) sunLight.position[k] = float(v[k] / length * 1e10);
        // A 31/64 direction scale with ten fractional bits.
        for (unsigned k = 0; k < 3; ++k) directions[i][k] = int(496 * v[k] / length);
    }
    // A missing light or direction leaves only the ambient color.
    const auto& sun = sources[0];
    sunLight.color = sun.valid && sun.direction != std::array<float, 3>{} ? sun.color : std::array<std::uint8_t, 4>{};
    dirty = !initialized || directions != lastDirections;
    initialized = true;
    if (!dirty) return;
    lastDirections = directions;
    const auto& normals = normalField();
    for (unsigned m = 0; m < 2; ++m) {
        auto& rgba = images[m].rgba;
        for (unsigned pixel = 0; pixel < normals.size(); ++pixel) {
            Triple rgb{};
            for (const auto& light : mapLights[m]) {
                const int weight = contribution(light.falloff, directions[light.source], normals[pixel]);
                for (int k = 0; k < 3; ++k) rgb[k] += (weight * light.color[k] + 128) >> 8;
            }
            for (int k = 0; k < 3; ++k) rgba[pixel * 4 + k] = std::uint8_t(std::min(rgb[k], 255));
        }
    }
}

}  // namespace native::race
