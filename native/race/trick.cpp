#include "trick.hpp"

#include <algorithm>
#include <cmath>

#include "physics_math.hpp"

namespace native::course {
using namespace math;
namespace {
// 0x80891800, 0x80891810 and 0x80891820.
constexpr Trick::Spin flipSpin{11, 1.5f, .9f, .0018f}, doubleSpin{14, 1.5f, .9f, .0006f},
    sideSpin{7.5f, 2.5f, .93f, .05f};
constexpr float radians = .0174532924f;  // 0x8089188C

// Maximum elevation and extra lift in degrees by weight class and mode (0x80891830).
constexpr float liftTable[3][3][2] = {
    {{40, 15}, {45, 20}, {45, 20}}, {{36, 13}, {42, 18}, {42, 18}}, {{32, 11}, {39, 16}, {39, 16}}};
// Landing boost durations by mode for karts and bikes (0x808B5AA8).
constexpr unsigned landingBoost[2][3] = {{40, 70, 85}, {45, 80, 95}};

// EGG::Math::sin and cos take radians and index the 256-sample table (0x8022F860).
std::array<float, 2> sinCos(float angle) { return sinCosIndex(angle * 40.7436637878418f); }

// EGG::Quatf::setRPY (0x80239F58): Z, then Y, then X.
Orientation fromRollPitchYaw(float roll, float pitch, float yaw) {
    const auto [sz, cz] = sinCos(.5f * yaw);
    const auto [sy, cy] = sinCos(.5f * pitch);
    const auto [sx, cx] = sinCos(.5f * roll);
    const float czcy = cz * cy, szsy = sz * sy, czsy = cz * sy, szcy = sz * cy;
    return {czcy * sx - szsy * cx, czsy * cx + szcy * sx, szcy * cx - czsy * sx, czcy * cx + szsy * sx};
}
}  // namespace

Trick::Landing Trick::contact(bool grounded, bool trickableGround) {
    // Status +0xA6 counts down every update and refreshes to 3 on trickable ground. The flag at
    // status +8 bit 30 follows it only while grounded, so it holds through a flight.
    trickableTicks = std::max(0, trickableTicks - 1);
    if (!grounded) return {};
    if (trickableGround) trickableTicks = 3;
    trickableFlag = trickableTicks >= 1;
    if (!active || airLeft >= 1) return {};
    // 0x8057F7A8 then 0x805766B8.
    Landing landing{landingBoost[bike][mode], {}};
    if (rotating) landing.settle = spinQuat;
    active = rotating = rampWindow = false;
    return landing;
}

std::optional<Orientation> Trick::update(std::uint8_t input, const Air& air) {
    airLeft = std::max(0, airLeft - 1);
    std::optional<Orientation> spin;
    if (rotating) {
        rotate();
        spin = spinQuat;
    }
    // 0x80575B38. Mask 0x461 also covers damage and half-pipes, which have no port yet.
    const bool blocked = request || active;
    if (!blocked && input) {
        direction = input;
        buffer = 14;
    }
    const bool window = air.airtime >= 1 && air.airtime <= 10 && buffer >= 1 &&
                        (trickableFlag || air.rampType >= 0) && !blocked;
    if (window) {
        if (air.airtime > 2) request = true;
        if (air.rampBoost) rampWindow = true;
    } else {
        buffer = std::max(0, buffer - 1);
    }
    if (air.grounded && !air.rampContact) rampWindow = false;
    return spin;
}

bool Trick::tryStart(float cappedSpeedRatio, int rampType) {
    if (!request) return false;
    request = false;
    if (!(cappedSpeedRatio > .5f)) return false;
    mode = rampType == 0 ? 2 : rampType == 1 ? 1 : 0;
    setup();
    active = true;
    airLeft = 5;
    trickableTicks = 0;
    return true;
}

void Trick::setup() {
    // 0x8057616C for karts and 0x8057689C for bikes choose the spin and its sign.
    rotation = {};
    rotating = false;
    spinQuat = {};
    if (bike) {
        if (mode == 0 && direction != 3 && direction != 4) return;
        rotation.category = mode == 0 ? 6 : direction;
        rotation.sign = (mode == 0 ? direction == 4 : direction == 2 || direction == 4) ? -1.f : 1.f;
    } else {
        if (mode == 0) return;
        rotation.category = direction <= 2 ? 5 : direction;
        rotation.sign = (direction <= 2 ? direction == 1 : direction == 4) ? -1.f : 1.f;
    }
    // 0x80576460.
    rotation.spin = mode == 1 ? &flipSpin : mode == 2 ? &doubleSpin : &sideSpin;
    rotation.maximum = mode == 1 ? 360.f : mode == 2 ? 720.f : 180.f;
    rotation.speed = rotation.spin->speed;
    rotating = true;
}

void Trick::rotate() {
    // 0x805764FC and 0x80576994.
    auto& r = rotation;
    r.speed = std::max(r.speed * r.coefficient, r.spin->floor);
    r.coefficient = std::max(r.coefficient - r.spin->step, r.spin->minimum);
    r.angle = std::min(r.angle + r.speed, r.maximum);
    const float turn = radians * r.angle;
    switch (r.category) {
        case 1:
        case 2:
            spinQuat = fromRollPitchYaw(-turn * r.sign, 0, 0);
            break;
        case 3:
        case 4:
            spinQuat = fromRollPitchYaw(0, turn * r.sign, 0);
            break;
        case 5:
            spinQuat = fromRollPitchYaw(0, 0, -turn * r.sign);
            break;
        case 6: {
            // A sideways bike stunt leans by the sine of its angle (0x711111 = 256 / 360).
            const float s = sinCosIndex(.711111128f * r.angle)[0];
            const float side = s * r.sign;
            spinQuat = fromRollPitchYaw(-.34906584f * s, -1.04719758f * side, .34906584f * side);
            break;
        }
    }
}

std::optional<Position3> Trick::lift(Position3 drive, Position3 projected, Position3 smoothedUp, unsigned weightClass,
                                     unsigned mode) {
    const auto [cap, extra] = liftTable[std::min(weightClass, 2u)][mode];
    const float elevation = 90.f - separationAngle({0, 1, 0}, projected);
    if (!(elevation <= cap)) return {};
    const float added = cap < elevation + extra ? cap - elevation : extra;
    // EGG::Matrix34f::setAxisRotation with the unnormalized axis (0x802303BC).
    const Position3 axis{smoothedUp[1] * drive[2] - smoothedUp[2] * drive[1],
                         smoothedUp[2] * drive[0] - smoothedUp[0] * drive[2],
                         smoothedUp[0] * drive[1] - smoothedUp[1] * drive[0]};
    const auto [s, c] = sinCos(.5f * -(radians * added));
    const auto m = Orientation{axis[0] * s, axis[1] * s, axis[2] * s, c}.transform({});
    // PSMTXMultVec (0x8019A91C) pairs the terms with fused multiply-adds.
    const auto row = [&](unsigned i) {
        return std::fma(m[i + 2], drive[2], m[i] * drive[0]) + std::fma(m[i + 3], 1.f, m[i + 1] * drive[1]);
    };
    return Position3{row(0), row(4), row(8)};
}

}  // namespace native::course
