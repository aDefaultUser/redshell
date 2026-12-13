#pragma once

#include <array>
#include <cmath>
#include <optional>

#include "course_physics.hpp"
#include "physics_math.hpp"

namespace native::course {

// What one update's queries met of soft walls (attribute bit 15), for the contact pass after them
// (0x80594BD4).
struct SoftWallContacts {
    struct Wheel {
        bool soft{};  // the query set a soft wall apart (805B6F4C, collision flag 0x200)
        bool floor{};
        Position3 normal{};  // the deepest soft wall's normal (collision info +0x28)
        float bottom{};      // the probe's height less its radius (8056EA04)
    };
    std::array<Wheel, 4> wheels{};
    unsigned wheelCount{};
    bool bike{};
    bool bodySoft{};             // BodyContact::soft
    bool bodyWall{};             // BodyContact::sideWall
    Position3 bodyWallNormal{};  // the body's normalized wall normal sum (+0x24)
    Position3 bodyLift{};        // the body's displacement after a wall without floor (+0x54)
    float cornerPeak{};          // KartCollide +0x68
};

namespace soft_wall {
using namespace math;

// EGG::Vector3f::normalise (0x80243ADC).
inline Position3 unit(Position3 v) {
    const float length = root(dot(v, v));
    return length > 0 ? v * (1.f / length) : v;
}

// VEC3_perpInPlane (0x805AE9EC) with normalization: (n x v) x n, none when v lies along n.
inline Position3 perpInPlane(Position3 v, Position3 n) {
    if (std::abs(dot(n, v)) == 1) return {};
    const Position3 c{n[1] * v[2] - n[2] * v[1], n[2] * v[0] - n[0] * v[2], n[0] * v[1] - n[1] * v[0]};
    return unit({c[1] * n[2] - c[2] * n[1], c[2] * n[0] - c[0] * n[2], c[0] * n[1] - c[1] * n[0]});
}
}  // namespace soft_wall

// KartState +0x10 bits 2, 8 and 0x20, the soft wall normal (+0x34) and the shove timer (+0x6C).
struct SoftWall {
    bool contact{};  // bit 2: wheel queries sweep from the kart's position (0x80599850)
    bool pushing{};  // bit 8: the shove before the body query and a tire grip of .01 (0x8059A8EC)
    bool steep{};    // bit 0x20
    unsigned timer{};
    Position3 normal{};

    // The contact pass (0x80594BD4), then the steep wall's end in the update after it (0x80596A74).
    void update(const SoftWallContacts& seen) {
        using namespace math;
        // Bits 2 and 8 last until the timer runs out, bit 0x20 below.
        if (timer && !--timer) contact = pushing = false;
        // Soft wheels count only while their bottoms average less than 40 above those of the
        // wheels on plain floor (KartCollide +0x54..+0x60, 0x80594C9C).
        float softSum = 0, floorSum = 0;
        unsigned softWheels = 0, floorWheels = 0, grounded = 0;
        for (unsigned i = 0; i < seen.wheelCount; ++i) {
            const auto& wheel = seen.wheels[i];
            if (wheel.floor) ++grounded;
            if (wheel.soft) {
                softSum += wheel.bottom;
                ++softWheels;
            } else if (wheel.floor) {
                floorSum += wheel.bottom;
                ++floorWheels;
            }
        }
        const bool low =
            softWheels && (!floorWheels || softSum / float(softWheels) - floorSum / float(floorWheels) < 40);
        unsigned count = 0;
        Position3 sum{};
        if (low) {
            for (unsigned i = 0; i < seen.wheelCount; ++i) {
                if (!seen.wheels[i].soft) continue;
                ++count;
                sum = sum + seen.wheels[i].normal;
            }
        }
        const bool bodySoft = low && seen.bodySoft;
        if (bodySoft) {
            ++count;
            sum = sum + seen.bodyWallNormal;
        }
        const auto steepWall = !timer && seen.bodyWall ? steepNormal(seen) : std::nullopt;
        if (steepWall) sum = *steepWall;
        if (count || steepWall) {
            contact = true;
            normal = soft_wall::unit(sum);
            if (steepWall) steep = true;
            if (bodySoft || steepWall || (count && seen.bike)) {
                pushing = true;
                timer = steepWall ? 20 : 10;
            }
        }
        if (steep && !pushing && (!seen.bodyWall || (grounded && grounded == seen.wheelCount))) steep = false;
    }

    // 0x80596E50: the shove, along the normal for a steep wall, else along its part in the
    // smoothed up plane and harder the more it faces down. Either strength takes the kart's Y
    // scale (a press) before it meets the vector.
    Position3 push(Position3 smoothedUp, float scaleY) const {
        using namespace math;
        if (steep) return normal * (10.f * scaleY);
        float strength = 5;
        const float along = dot(normal, smoothedUp);
        if (along < 0) strength = strength + -along * 10.f;
        return soft_wall::perpInPlane(normal, smoothedUp) * (strength * scaleY);
    }

private:
    // 0x8059522C: a body wall without floor that lifts the kart and faces up, crossed against its
    // lift or once any body sphere met a full corner, gives its horizontal normal.
    static std::optional<Position3> steepNormal(const SoftWallContacts& seen) {
        using namespace math;
        if (!(seen.bodyLift[1] > 1)) return std::nullopt;
        const auto lift = soft_wall::unit(seen.bodyLift);
        const auto wall = seen.bodyWallNormal;
        if (!(lift[1] > .8f) || !(wall[1] > .85f)) return std::nullopt;
        if (!(lift[0] * wall[0] + lift[2] * wall[2] < 0) && !(seen.cornerPeak >= 1)) return std::nullopt;
        const auto flat = soft_wall::unit({wall[0], 0, wall[2]});
        if (root(flat[0] * flat[0] + flat[2] * flat[2]) < .05f) return Position3{lift[0], 0, lift[2]};
        return flat;
    }
};

// 0x805B6A9C: while a steep soft wall holds, a body sphere's wall hit without floor that faces
// away from the soft normal (dot below .3) is dropped whole.
inline bool dropsSteepWall(std::optional<Position3> steepNormal, const GroundContact& hit) {
    return steepNormal && (hit.types & CoursePhysics::wallMask) && !(hit.types & CoursePhysics::floorMask) &&
           math::dot(*steepNormal, hit.wallNormal) < .3f;
}

}  // namespace native::course
