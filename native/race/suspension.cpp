#include "suspension.hpp"

#include <algorithm>
#include <stdexcept>

#include "physics_math.hpp"

namespace native::course {
using namespace math;

Position3 localToWorld(const Transform3& pose, Position3 point) {
    Position3 world{};
    for (unsigned i = 0; i < 3; ++i) {
        const auto* row = pose.data() + 4 * i;
        world[i] = std::fma(row[2], point[2], row[0] * point[0]) + (row[3] + row[1] * point[1]);
    }
    return world;
}

namespace {
Position3 downAxis(const Transform3& pose) { return {-pose[1], -pose[5], -pose[9]}; }
}  // namespace

KartGeometry::KartGeometry(BytesView bsp, BytesView bikeParts, unsigned vehicleId, BytesView kartParam)
    : bike(vehicleId >= 18) {
    // The first word of the kartParam row selects the wheels per axle (80891BD8, 80891BE0).
    // Type 3 is the three-wheel kart, with one wheel at the front center.
    unsigned layout = bike ? 1 : 0;
    if (!kartParam.empty()) {
        if (kartParam.size() < 4 || word(kartParam, 0) <= vehicleId) throw std::invalid_argument("Invalid kart table");
        layout = word(kartParam, 4 + std::size_t(vehicleId) * 396);
        if (layout > 3) throw std::invalid_argument("Invalid kart wheel layout");
    }
    constexpr unsigned front[]{2, 1, 1, 1}, rear[]{2, 1, 1, 2};
    for (unsigned i = 0; i < front[layout]; ++i) hubSlots[hubCount++] = i;
    for (unsigned i = 0; i < rear[layout]; ++i) hubSlots[hubCount++] = 2 + i;
    if (bike) {
        if (vehicleId >= 36 || bikeParts.size() != 4 + 18 * 176 || word(bikeParts, 0) != 18)
            throw std::invalid_argument("Invalid bike parts table");
        fixedFork = vehicleId == 27;
        const auto row = bikeParts.subspan(4 + (vehicleId - 18) * 176, 176);
        handlebar = vector(row, 12);
        handlebarAngles = vector(row, 24);
        for (float value : handlebar)
            if (!std::isfinite(value)) throw std::invalid_argument("Invalid bike handlebar position");
        for (float value : handlebarAngles)
            if (!std::isfinite(value)) throw std::invalid_argument("Invalid bike handlebar rotation");
    }
    if (bsp.size() < 0x25c) throw std::invalid_argument("Truncated vehicle geometry");
    clearance = scalar(bsp, 0);
    dimensions = vector(bsp, 0x184);
    massOffset = vector(bsp, 0x190);
    angularFactor = scalar(bsp, 0x19c);
    for (unsigned i = 0; i < body.size(); ++i) {
        const unsigned at = 4 + i * 24;
        if (!half(bsp, at)) continue;
        const auto center = vector(bsp, at + 4);
        const float size = scalar(bsp, at + 16);
        if (!(size > 0)) throw std::invalid_argument("Invalid kart collision sphere");
        for (float v : center) radius = std::max(radius, std::abs(v) + size);
        halfLength = std::max(halfLength, std::abs(center[2]) + size);
        body[bodyCount++] = {center, size, half(bsp, at + 20) != 0};
    }
    halfLength *= .5f;
    for (unsigned i = 0; i < wheels.size(); ++i) {
        const unsigned at = 0x1a4 + (i / 2) * 0x2c;
        if (!half(bsp, at)) throw std::invalid_argument("Missing kart axle");
        auto& wheel = wheels[i];
        wheel.anchor = vector(bsp, at + 16);
        if (i & 1) wheel.anchor[0] = -wheel.anchor[0];
        wheel.stiffness = scalar(bsp, at + 4);
        wheel.damping = scalar(bsp, at + 8);
        wheel.travel = scalar(bsp, at + 12);
        wheel.radius = scalar(bsp, at + 32);
        wheel.contactRadius = scalar(bsp, at + 36);
        if (scalar(bsp, at + 28) != 0) throw std::invalid_argument("Angled suspension is not supported");
        if (!(wheel.travel > 0 && wheel.radius > 0 && wheel.contactRadius > 0))
            throw std::invalid_argument("Invalid suspension geometry");
    }
}

void WheelState::reset(const WheelGeometry& geometry, const Transform3& pose) {
    initial = true;
    length = geometry.travel;
    tireRadius = geometry.radius;
    const auto anchor = localToWorld(pose, geometry.anchor);
    center = anchor + downAxis(pose) * length;
    offset = center - anchor;
    previousProbe = {pose[3], pose[7] + 100, pose[11]};
}

Suspension Suspension::place(const WheelGeometry& geometry, const WheelState& wheel, const Transform3& pose,
                             float scale, Position3 lateral, WheelPress press) {
    Suspension result;
    auto mount = geometry.anchor * scale;
    mount[1] *= press.y;
    result.anchor = localToWorld(pose, mount);
    result.down = downAxis(pose);
    const float travelScale = scale * press.travel;
    const auto travel = std::clamp(wheel.length + 5.f * travelScale, 0.f, geometry.travel * travelScale);
    result.candidate = result.anchor + result.down * travel;
    result.probe = result.candidate + result.down * ((wheel.tireRadius * press.y - geometry.contactRadius) * scale);
    result.probe = result.probe + lateral;
    result.radius = wheel.initial ? 10.f : scale * geometry.contactRadius;
    return result;
}

Suspension Suspension::cast(const CourseQuery& course, const WheelGeometry& geometry, const WheelState& wheel,
                            const Transform3& pose, float scale, Position3 lateral, WheelPress press) {
    auto result = place(geometry, wheel, pose, scale, lateral, press);
    // The wheel query passes a soft wall record (805B6F4C), which keeps bit 15 faces out of its
    // result. Their displacement still joins the wheel's.
    result.contact = course.sphere(result.probe, wheel.previousProbe, result.radius, CoursePhysics::kartMask,
                                   SoftWalls::setApart);
    if (result.contact.softWall)
        result.contact.displacement = result.contact.displacement + result.contact.softWall.displacement();
    return result;
}

// 0x80599690: a wheel touching a wall alone keeps its shape flags clear and ignores the displacement.
Position3 Suspension::hub() const {
    return contact.types & CoursePhysics::floorMask ? candidate + contact.displacement : candidate;
}

float Suspension::reach() const { return dot(down, hub() - anchor); }

Position3 Suspension::tireBottom(float tireRadius, float scale) const { return hub() + down * (tireRadius * scale); }

SpringForce Suspension::resolve(const WheelGeometry& geometry, WheelState& wheel, float verticalSpeed, float maxForce,
                                Position3 bodyCorrection, float scale, WheelPress press) const {
    const auto before = wheel.offset;
    const auto pivot = anchor + bodyCorrection;
    const float limit = geometry.travel * (scale * press.travel);
    const bool floor = contact.types & CoursePhysics::floorMask;
    // The effective tire radius moves a tenth of the way to its target on every update. A floor's
    // depth code (attribute bits 11 and 12) sinks the target 3 units per step. The next cast uses it.
    float target = geometry.radius;
    if (floor) target -= 3.f * float((contact.floorAttribute >> 11) & 3);
    wheel.tireRadius = wheel.tireRadius + .1f * (target - wheel.tireRadius);
    wheel.length = std::clamp(dot(down, hub() - pivot), 0.f, limit);
    wheel.center = pivot + down * wheel.length;
    wheel.offset = wheel.center - pivot;
    wheel.previousProbe = probe;
    wheel.initial = false;
    SpringForce force{anchor};
    if (!floor) return force;

    // Suspension damping uses the previous offset relative to the pivot. The force
    // is measured after reprojecting the constrained hub onto the suspension axis.
    const auto delta = wheel.center - anchor;
    const float compression = limit - std::max(0.f, dot(down, delta));
    const float rate = dot(down, before - delta);
    force.rotational = down * -(geometry.stiffness * compression + geometry.damping * rate);
    force.linear = force.rotational;
    const Position3 lateral{force.rotational[0], 0, force.rotational[2]};
    const float slope = contact.floorNormal[1] * dot(contact.floorNormal, lateral);
    force.linear[1] = verticalSpeed > 5 ? 0 : std::min(maxForce, force.linear[1] + slope);
    return force;
}
}  // namespace native::course
