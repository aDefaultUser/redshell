#pragma once

#include <array>
#include <cmath>
#include <cstdint>

namespace port::dynamics {

struct Vec3 {
    float x, y, z;
    constexpr bool operator==(const Vec3&) const = default;
};

struct Pose {
    std::array<std::array<float, 4>, 3> rows;

    constexpr std::array<Vec3, 3> axes() const {
        std::array<Vec3, 3> basis{};
        for (std::size_t i = 0; i < basis.size(); ++i)
            basis[i] = {rows[0][i], rows[1][i], rows[2][i]};
        return basis;
    }
};

struct RespawnTimers {
    std::int16_t first, second;

    constexpr bool active() const { return first > 0 || second > 0; }
};

struct SurfaceBlend {
    Vec3 difference;
    Vec3 step;
    Vec3 velocity;
};

inline Vec3 scale(Vec3 v, double factor) {
    // Preserve the incoming component's NaN payload when the factor is also NaN.
    const auto multiply = [factor](float value) {
        return std::isnan(value) ? value : static_cast<float>(value * factor);
    };
    return {multiply(v.x), multiply(v.y), multiply(v.z)};
}

inline SurfaceBlend approach(Vec3 current, Vec3 target, double amount) {
    // The difference and the scaled step each round before the next operation.
    const Vec3 difference{target.x - current.x, target.y - current.y, target.z - current.z};
    Vec3 step = scale(difference, amount);
    if (std::isnan(amount)) step.x = static_cast<float>(amount);
    const auto add = [](float value, float change) {
        return std::isnan(value) ? value : value + change;
    };
    return {difference, step, {add(current.x, step.x), add(current.y, step.y), add(step.z, current.z)}};
}

struct Damping {
    double primary, secondary;
    constexpr double factor(bool usePrimary) const { return usePrimary ? primary : secondary; }

    Vec3 road(Vec3 current, bool usePrimary) const {
        const double scaleBy = factor(usePrimary);
        return {static_cast<float>(current.x * scaleBy), static_cast<float>(current.y * scaleBy),
                static_cast<float>(current.z * scaleBy)};
    }

    Vec3 water(Vec3 current, bool usePrimary, float vertical = 0.0f) const {
        auto velocity = road(current, usePrimary);
        velocity.y = vertical;
        return velocity;
    }
};

}  // namespace port::dynamics
