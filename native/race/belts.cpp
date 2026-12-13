#include "belts.hpp"

#include <algorithm>
#include <cstdlib>
#include <numbers>

#include "physics_math.hpp"

namespace native::course {
using namespace math;
namespace {
constexpr float easySpeed = 20, crossingSpeed = 28;  // ObjBeltEasy and ObjBeltCrossing +0xAC
constexpr float curveSpeed = .006f, curveEase = 60;  // 0x808D43C8 and 0x808D43CC

// RKSystem_ex or its negation (VEC3_fromNeg keeps the signed zeros), scaled by the belt speed.
Position3 alongX(bool positive, float speed) {
    return (positive ? Position3{1, 0, 0} : Position3{-1, -0.f, -0.f}) * speed;
}
}  // namespace

Belts::Belts(std::span<const BeltObject> objects) {
    // EGG::Matrix34f::makeR((0, pi/2, 0)) with the table trigonometry, as in 0x807FC90C.
    const auto [sine, cosine] = sinCosIndex((std::numbers::pi_v<float> / 2) * (128 / std::numbers::pi_v<float>));
    for (const auto& object : objects) {
        switch (object.id) {
            case 602: easy = true; break;
            case 603: crossing = true; break;
            case 604:
                curves.push_back({object.position, std::int16_t(object.settings[1]) == 1,
                                  std::int16_t(object.settings[2]) * 60, std::int16_t(object.settings[3]) * 60,
                                  {cosine, sine, -sine, cosine}});
                break;
            default: break;
        }
    }
}

// The +0x124 velocity functions: 0x807FC62C (Easy), 0x807FC7D8 (Crossing) and 0x807FC9D4 (CurveA).
// Without an object attachment in the query (the kart's queries pass none), every object of the
// variant's class accepts the face, and the first one's velocity is kept.
std::optional<Position3> Belts::velocity(unsigned variant, Position3 at, std::int32_t counter) const {
    switch (variant) {
        case 0: case 1:
            if (!crossing) return {};
            return alongX(variant == 1, crossingSpeed);
        case 2: case 3:
            if (!easy) return {};
            return alongX(variant == 2, easySpeed);
        case 4: case 5: {
            if (curves.empty()) return {};
            const auto& curve = curves.front();
            const float dx = at[0] - curve.position[0], dz = at[2] - curve.position[2];
            const auto& m = curve.rotation;
            const Position3 tangent{m[0] * dx + m[1] * dz, 0, m[2] * dx + m[3] * dz};
            const bool flag = curve.first < counter && counter <= curve.second ? !curve.reversed : curve.reversed;
            const float sign = (variant == 4) == flag ? 1.f : -1.f;
            const auto ticks = std::min(std::abs(counter - curve.first), std::abs(counter - curve.second));
            const float scale = float(ticks) <= curveEase ? (curveSpeed * float(ticks)) / curveEase : curveSpeed;
            return tangent * sign * scale;
        }
        default: return {};
    }
}

void BeltContacts::add(bool touchedBelt, const std::optional<Position3>& velocity) {
    ++floors;
    beltFloor = beltFloor || touchedBelt;
    if (!velocity) return;
    ++belts;
    sum = sum + *velocity;
}

Position3 updateMovingRoad(Position3& eased, const BeltContacts& contacts, const MovingRoadState& state) {
    if (state.detached || !contacts.belts) {
        const float factor = contacts.floors ? .7f : state.airFrames < 20 ? 1.f : .9f;
        eased = eased * factor;
        return eased;
    }
    auto target = contacts.sum * (1.f / float(contacts.floors));
    if (contacts.beltFloor) {
        const auto& d = state.direction;
        if (state.powered) {
            // RKGeom::projUnit: only a push along the drive direction stays.
            target = d * dot(d, target);
            if (dot(target, d) < 0) target = {};
        } else if (state.cpu) {
            // RKGeom::projAndRej: a CPU keeps PlayerSub+0x5C of a push against its direction.
            auto along = d * dot(d, target);
            const auto across = target - along;
            if (dot(along, d) < 0) along = along * state.cpuBackward;
            target = along + across;
        }
    }
    // KartPhysics::setMovingRoadVel (0x805A0050).
    eased = eased + (target - eased) * .2f;
    return eased;
}

}  // namespace native::course
