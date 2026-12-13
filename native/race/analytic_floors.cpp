#include "analytic_floors.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "course_physics.hpp"
#include "physics_math.hpp"
#include "table_trig.hpp"

namespace native::course {
namespace {

using trig::cosIndex, trig::sinCosIndex, trig::sinIndex;

constexpr float pi = std::numbers::pi_v<float>, toIndex = 128 / std::numbers::pi_v<float>;

// The frame counter passes through a single-precision conversion before use.
std::int32_t counted(std::int32_t counter) { return std::int32_t(float(std::uint32_t(counter))); }

// Deeper contacts than 300 are scaled down and those of 600 or more ignored.
bool limitDepth(float& depth) {
    if (!(0 < depth) || !(depth < 600)) return false;
    if (300 < depth) depth = float(0.2 * double(depth));
    return true;
}

// ObjTuribashi (0x80806C24). The deck runs along Z and sways about an axis 1000 above the
// object, with a raised plank every 1/37 of the half length and a 0.156 slope. Only road
// faces see it, as wood (variant 4), and the push is straight up.
AnalyticFloors::Contact bridge(Position3 d, float radius, std::uint32_t mask, std::int32_t counter) {
    constexpr float halfLength = 7243.31982421875f, pivotFactor = 2000, fullWidth = 2;
    static const float halfWidth = float(0x1.02ab851eb8522p+9 * double(0.8f));  // constructor
    constexpr std::int16_t period = 160;
    if (std::abs(d[2]) > halfLength || std::abs(d[0]) > fullWidth * halfWidth) return {};

    float roll = 0;
    const std::int32_t frame = counted(counter);
    if (counter >= 240) {
        const float t = -d[2] / halfLength;
        const float lag = 0.7f * t, below = t - 1.f, above = 1.f + t;
        const float phase = (pi * float(2 * (frame % period))) / float(period);
        const float wave = sinIndex(toIndex * (phase + lag));
        roll = 0.12f * (above * (above * (below * (below * wave))));
    }
    if (!(mask & 1)) return {};

    const auto [sine, cosine] = sinCosIndex(toIndex * roll);
    const float along = d[2] / halfLength;
    const float plank = std::abs(30.f * cosIndex(toIndex * (.5f * (pi * (37.f * along))))) + 25.f;
    const float pivot = pivotFactor * -.5f;
    float depth = (radius + plank) + 0.156f * d[2];
    depth = -d[0] * sine + depth;
    depth = cosine * (-d[1] - pivot) + depth;
    depth = pivot + depth;
    if (!limitDepth(depth)) return {};
    return {1u << 0, depth, {sine, cosine, 0}, {0, depth, 0}, 0x0080};
}

// ObjAmi (0x80808CA8 with 0x80808308). The net runs from the object toward -Z, falling 910
// per radian of the length phase, while a standing wave of 550 cycles every 70 frames. Any
// floor query sees it as trickable type 29 with one fixed normal. The game's wave number
// along the net, end boost zone and sticky push read static variables that nothing writes,
// so they stay at zero and the last two never apply.
AnalyticFloors::Contact net(Position3 d, float radius, std::uint32_t mask, std::int32_t counter) {
    constexpr float length = 13800, halfWidth = 2600, waveNumber = 0;
    const float s = d[2] * -1.f;
    if (0 > s || s > length || std::abs(d[0]) > halfWidth) return {};
    if (!(mask & CoursePhysics::floorMask)) return {};

    const float u = (pi * (2.f * s)) / length;
    const float time = (pi * float(counted(counter))) / 35.f;
    const float wave = sinIndex(toIndex * (u * waveNumber + time));
    const float sag = sinIndex(toIndex * (u * .5f));
    const float height = (550.f * sag) * wave - 910.f * u;
    float depth = radius - (d[1] - height);
    if (!limitDepth(depth)) return {};
    static const Position3 normal = [] {  // EGG::Vector3f::normalise2
        const Position3 v{0, 1.5f, -.5f};
        const float scale = math::inverseRoot((v[0] * v[0] + v[1] * v[1]) + v[2] * v[2]);
        return Position3{v[0] * scale, v[1] * scale, v[2] * scale};
    }();
    return {1u << 29, depth, normal, {normal[0] * depth, normal[1] * depth, normal[2] * depth}, 0x201d};
}

}  // namespace

AnalyticFloors::Contact AnalyticFloors::contact(const Placement& object, Position3 center, float radius,
                                                std::uint32_t mask, std::int32_t frame) {
    using math::operator-;
    const auto d = center - object.position;
    return object.id == bridgeId ? bridge(d, radius, mask, frame)
           : object.id == netId  ? net(d, radius, mask, frame)
                                 : Contact{};
}

}  // namespace native::course
