#include "cannon.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <numbers>

namespace native::race {
namespace {

// Disc profiles by marker setting. Settings below zero use the first one.
constexpr CannonProfile standard[] = {{500, 0, 6000, -1}, {500, 5000, 6000, -1}, {120, 2000, 1000, 45}};

// Retro Rewind's exit speed changes at this displayed engine class.
constexpr unsigned slowerExitClass = 175;

// A turn has 256 samples. Values and slopes are independently rounded to six decimals.
float sampleWave(float index, bool cosine = false) {
    struct Sample {
        float value, slope;
    };
    static const auto samples = [] {
        std::array<Sample, 256> table{};
        const auto round6 = [](double x) { return float(std::round(x * 1e6) * 1e-6); };
        for (unsigned i = 0; i < table.size(); ++i) {
            const double a = std::sin(i * std::numbers::pi / 128);
            const double b = std::sin((i + 1) * std::numbers::pi / 128);
            table[i] = {round6(a), round6(b - a)};
        }
        return table;
    }();
    if (!std::isfinite(index)) return 0;
    const float x = std::fmod(std::abs(index), 256.f);
    const auto cell = static_cast<unsigned>(x);
    const auto [value, slope] = samples[(cell + (cosine ? 64 : 0)) % samples.size()];
    const float y = value + slope * (x - float(cell));
    return !cosine && index < 0 ? -y : y;
}

// Marker rotation is Z * Y * X. The lateral axis is up cross forward, flattened.
Vec3 lateralAxis(Vec3 degrees) {
    const auto index = [](float angle) {
        return (angle * (std::numbers::pi_v<float> / 180.f)) * float(128 / std::numbers::pi);
    };
    const float x = index(degrees.x), y = index(degrees.y), z = index(degrees.z);
    const float cx = sampleWave(x, true);
    return {cx * sampleWave(y, true), 0, -(cx * sampleWave(z, true) * sampleWave(y) + sampleWave(x) * sampleWave(z))};
}

}  // namespace

std::vector<CannonProfile> readCannonProfiles(std::span<const std::uint8_t> bytes) {
    auto word = [&](std::size_t i) {
        return (std::uint32_t(bytes[i]) << 24) | (std::uint32_t(bytes[i + 1]) << 16) |
               (std::uint32_t(bytes[i + 2]) << 8) | bytes[i + 3];
    };
    auto scalar = [&](std::size_t i) { return std::bit_cast<float>(word(i)); };
    // LE-X header: magic, major version in the high half, then the first section offset.
    if (bytes.size() < 16 || word(0) != 0x4c452d58 || (word(4) >> 16) != 1) return {};
    std::size_t cursor = word(12);
    while (cursor >= 16 && cursor <= bytes.size() - 8) {
        const auto tag = word(cursor);
        const auto size = word(cursor + 4);
        cursor += 8;
        if (tag == 0 || size > bytes.size() - cursor) break;
        if (tag == 0x43414e4e && size >= 4) {  // CANN starts with its profile count
            const auto count = word(cursor);
            if (count > (size - 4) / 16) return {};
            std::vector<CannonProfile> entries;
            for (std::size_t i = 0; i < count; ++i) {
                const auto p = cursor + 4 + i * 16;
                const CannonProfile entry{scalar(p), scalar(p + 4), scalar(p + 8), scalar(p + 12)};
                if (!(entry.speed > 0) || !std::isfinite(entry.speed) || !std::isfinite(entry.arcHeight) ||
                    !std::isfinite(entry.decelerationDistance) || !std::isfinite(entry.endSpeed))
                    return {};
                entries.push_back(entry);
            }
            return entries;
        }
        cursor += size;
    }
    return {};
}

CannonCourse::CannonCourse(const CourseRoute& route, std::span<const std::uint8_t> lex, bool retro, unsigned cc)
    : markers(route.cannons) {
    if (!retro) return;
    if (cc >= slowerExitClass) exitFactor = 2.f / 3.f;
    custom = readCannonProfiles(lex);
}

std::optional<CannonProfile> CannonCourse::profile(unsigned index) const {
    if (index >= markers.size()) return {};
    const auto setting = static_cast<unsigned>(std::max(0, int(markers[index].setting)));
    if (setting < custom.size()) return custom[setting];
    if (setting < std::size(standard)) return standard[setting];
    return {};
}

Vec3 CannonFlight::destination(Vec3 at) const {
    return marker.position + lateral * dot(lateral, at - marker.position);
}

bool CannonFlight::start(const CannonCourse& course, unsigned index, Vec3 from, float base) {
    const auto chosen = course.profile(index);
    if (flying || !chosen || !(base > 0) || !std::isfinite(base)) return false;
    marker = course.marker(index);
    shape = *chosen;
    origin = position = from;
    lateral = lateralAxis(marker.rotation);
    const Vec3 delta = destination(from) - origin;
    distance = length(delta);
    // A trigger at or beside its marker has no direction to fly in.
    if (!(distance >= 30) || !std::isfinite(distance) || !(delta.x || delta.z)) return false;
    launch = normalized(delta * (1.f / distance));
    arcUp = normalized(cross(cross(launch, {0, 1, 0}), launch));
    baseSpeed = base;
    speed = exitSpeed = base * course.exitSpeedFactor();
    travel = {};
    flying = true;
    return true;
}

CannonStep CannonFlight::step() {
    if (!flying) return {position, launch, speed, true};
    // Only linear travel counts as progress, even while the kart follows the arc.
    const Vec3 delta = (destination(position) - origin) - travel;
    const float remaining = length(delta);
    const Vec3 aim = remaining > 0 ? delta * (1.f / remaining) : launch;
    if (remaining < 30 || delta.x * launch.x + delta.z * launch.z <= 0) {
        flying = false;
        return {position, aim, speed, true};
    }

    float step = shape.speed;
    speed = exitSpeed;
    if (remaining < shape.decelerationDistance) {
        const float target = shape.endSpeed > 0 ? shape.endSpeed : baseSpeed;
        step = target + (remaining / shape.decelerationDistance) * (step - target);
        if (shape.endSpeed > 0) speed = std::min(step, exitSpeed);
    }
    travel += launch * step;
    position = origin + travel;
    if (shape.arcHeight > 0) {
        // Height comes from the progress measured before this tick's advance.
        const float degrees = 180.f * (1.f - remaining / distance);
        position += arcUp * (shape.arcHeight * sampleWave(degrees * (256.f / 360.f)));
    }
    return {position, aim, speed, false};
}

}  // namespace native::race
