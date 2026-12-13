#include "dynamics.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>

#include "physics_math.hpp"
#include "soft_wall.hpp"

namespace native::course {
using namespace math;
namespace {
constexpr float epsilon = std::numeric_limits<float>::epsilon();
Position3 cross(Position3 a, Position3 b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

float normalize(Position3& v) {
    const float lengthSquared = dot(v, v);
    if (lengthSquared <= epsilon) return 0;
    const float length = root(lengthSquared);
    v = v * (1.f / length);
    return length;
}

// Map a contact impulse into angular velocity using the inverse inertia
// tensor in course space. The body rotation excludes visual lean.
struct InertiaResponse {
    Position3 arm;
    std::array<Position3, 3> world{};

    InertiaResponse(const RigidBody& body, Position3 lever) : arm(lever) {
        const auto matrix = body.rotation.transform({});
        const auto inertia = body.inverseInertia;
        for (unsigned i = 0; i < 3; ++i) {
            for (unsigned j = 0; j < 3; ++j) {
                const auto* a = matrix.data() + i * 4;
                const auto* b = matrix.data() + j * 4;
                float term = (a[0] * inertia[0]) * b[0];
                term = std::fma(a[1] * inertia[1], b[1], term);
                world[i][j] = std::fma(a[2] * inertia[2], b[2], term);
            }
        }
    }

    Position3 operator()(Position3 impulse) const {
        const auto twist = cross(arm, impulse);
        return {dot(world[0], twist), dot(world[1], twist), dot(world[2], twist)};
    }
};

Orientation between(Position3 from, Position3 to) {
    const float scale = root(std::max(0.f, 2 * (1 + dot(from, to))));
    if (scale <= epsilon) return {};
    const auto axis = cross(from, to) * (1.f / scale);
    return {axis[0], axis[1], axis[2], .5f * scale};
}

float sine(float radians) {
    constexpr double step = std::numbers::pi / 128;
    const float phase = std::abs(radians) * static_cast<float>(1 / step);
    const double angle = std::floor(phase) * step;
    const auto sample = [](double x) { return static_cast<float>(std::round(x * 1e6) / 1e6); };
    const double start = std::sin(angle);
    const float delta = sample(std::sin(angle + step) - start);
    return std::copysign(sample(start) + (phase - std::floor(phase)) * delta, radians);
}

}  // namespace

Orientation slerp(Orientation a, Orientation b, float t) {
    const auto cosine = std::clamp(a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w, -1.f, 1.f);
    const float angle = static_cast<float>(std::acos(std::abs(double(cosine))));
    const float denominator = sine(angle);
    float first = 1 - t, second = t;
    if (std::abs(denominator) >= 1e-5f) {
        const float part = t * angle;
        first = (1.f / denominator) * sine(angle - part);
        second = (1.f / denominator) * sine(part);
    }
    if (cosine < 0) second = -second;
    return {first * a.x + second * b.x, first * a.y + second * b.y, first * a.z + second * b.z,
            first * a.w + second * b.w};
}

Orientation Orientation::fromRollPitchYaw(float roll, float pitch, float yaw) {
    const auto sinCos = [](float angle) { return sinCosIndex(angle * 40.7436637878418f); };
    const auto [sz, cz] = sinCos(.5f * yaw);
    const auto [sy, cy] = sinCos(.5f * pitch);
    const auto [sx, cx] = sinCos(.5f * roll);
    const float czcy = cz * cy, szsy = sz * sy, czsy = cz * sy, szcy = sz * cy;
    return {czcy * sx - szsy * cx, czsy * cx + szcy * sx, szcy * cx - czsy * sx, czcy * cx + szsy * sx};
}

Orientation Orientation::operator*(Orientation b) const {
    return {((x * b.w + w * b.x) + y * b.z) - z * b.y, ((y * b.w + w * b.y) + z * b.x) - x * b.z,
            ((z * b.w + w * b.z) + x * b.y) - y * b.x, ((w * b.w - x * b.x) - y * b.y) - z * b.z};
}

Position3 Orientation::rotate(Position3 v) const {
    const Position3 axis{x, y, z};
    const auto p = cross(axis, v) + v * w;
    const Orientation q{p[0], p[1], p[2], -dot(axis, v)};
    const auto result = q * Orientation{-x, -y, -z, w};
    return {result.x, result.y, result.z};
}

Position3 Orientation::inverseRotate(Position3 v) const { return Orientation{-x, -y, -z, w}.rotate(v); }

Transform3 Orientation::transform(Position3 origin) const {
    return {1 - 2 * y * y - 2 * z * z, 2 * (x * y - w * z),       2 * (x * z + w * y),       origin[0],
            2 * (x * y + w * z),       1 - 2 * x * x - 2 * z * z, 2 * (y * z - w * x),       origin[1],
            2 * (x * z - w * y),       2 * (y * z + w * x),       1 - 2 * x * x - 2 * y * y, origin[2]};
}

void Orientation::normalize() {
    const float lengthSquared = x * x + y * y + z * z + w * w;
    if (lengthSquared <= epsilon) {
        *this = {};
        return;
    }
    const float scale = 1 / root(lengthSquared);
    x *= scale;
    y *= scale;
    z *= scale;
    w *= scale;
}

RigidBody::RigidBody(const KartGeometry& kart) : angularFactor(kart.angularFactor), bike(kart.bike) {
    Position3 inertia;
    const auto size = kart.dimensions, offset = kart.massOffset;
    for (unsigned i = 0; i < 3; ++i) {
        const unsigned j = (i + 1) % 3, k = (i + 2) % 3;
        inertia[i] =
            (1.f / 12) * (size[j] * size[j] + size[k] * size[k]) + (offset[j] * offset[j] + offset[k] * offset[k]);
    }
    const float determinant = inertia[0] * inertia[1] * inertia[2];
    if (!(determinant > 0)) throw std::invalid_argument("Invalid kart inertia");
    const auto scale = 1 / determinant;
    inverseInertia = {scale * (inertia[1] * inertia[2]), scale * (inertia[0] * inertia[2]),
                      scale * (inertia[0] * inertia[1])};
}

void RigidBody::integrate(float maxSpeed) {
    force[1] += gravity;
    acceleration = force;
    external = (external + acceleration) * .998f;
    angular = angular * .98f;

    // The drive model takes the component along the horizontal heading.
    const auto heading = rotation.rotate({0, 0, 1});
    Position3 forward{heading[0], 0, heading[2]};
    if (normalize(forward)) {
        const auto along = forward * dot(forward, external);
        external = external - along;
        const float lengthSquared = dot(along, along);
        tractionSpeed = lengthSquared > epsilon ? root(lengthSquared) * dot(heading, forward) : 0;
        if (dot(along, forward) < 0) tractionSpeed = -tractionSpeed;
    }
    drive[1] = std::min(drive[1], 120.f);
    velocity = external + drive + conveyor + water;
    speed = std::min(normalize(velocity), maxSpeed);
    velocity = velocity * speed;
    position = position + velocity;

    // Evaluate the inverse inertia twice, at the start and predicted torque.
    for (unsigned i = 0; i < 3; ++i) {
        const float first = inverseInertia[i] * torque[i];
        const float second = inverseInertia[i] * (torque[i] + first);
        const float cap = i == 2 ? .8f : .4f;
        angular[i] = std::clamp(angular[i] + (first + second) * .5f, -cap, cap);
    }
    angular[1] *= yawDamping;
    if (bike) angular[2] = 0;
    const auto spin = steering + drift + angular * angularFactor;
    if (dot(spin, spin) > epsilon) {
        const auto delta = rotation * Orientation{spin[0], spin[1], spin[2], 0};
        rotation.x += delta.x * .5f;
        rotation.y += delta.y * .5f;
        rotation.z += delta.z * .5f;
        rotation.w += delta.w * .5f;
        rotation.normalize();
    }
    const auto currentUp = rotation.rotate({0, 1, 0});
    auto target = up;
    if (bike) {
        auto heading = cross(cross(up, rotation.rotate({0, 0, 1})), up);
        normalize(heading);
        target = cross(heading, cross(bikeUp, heading));
        normalize(target);
    }
    if (std::abs(dot(currentUp, target)) < .9999f) {
        rotation = slerp(rotation, between(currentUp, target) * rotation, stabilization);
    }
    rotation.normalize();
    // KartPhysics::calc (0x8059F968) composes the special rotations before the update and
    // eases the decaying one toward identity after it.
    orientation = extra * rotation * (lean * (stunt * stuntDecay));
    orientation.normalize();
    local = rotation.inverseRotate(external);
    force = torque = steering = {};
    stuntDecay = slerp(stuntDecay, {}, .1f);
    stunt = {};
}

Position3 pressedCenter(const BodySphere& sphere, float pressY) {
    auto center = sphere.center;
    if (pressY == 1) return center;
    center[1] = center[1] * pressY + (pressY < 1 ? (1 - pressY) * sphere.radius : 0.f);
    return center;
}

Position3 sweptCenter(const BodySphere& sphere, float pressY) {
    auto center = sphere.center;
    if (pressY == 1) return center;
    center[1] = pressY < 1 ? center[1] + (1 - pressY) * sphere.radius : center[1] * pressY;
    return center;
}

BodyProbes sweptProbes(const KartGeometry& geometry, const Transform3& pose, float pressY) {
    BodyProbes result{};
    for (unsigned i = 0; i < geometry.bodyCount; ++i)
        result[i] = localToWorld(pose, sweptCenter(geometry.body[i], pressY));
    return result;
}

BodyProbes RigidBody::centers(const KartGeometry& geometry, float pressY) const {
    BodyProbes result{};
    for (unsigned i = 0; i < geometry.bodyCount; ++i)
        result[i] = position + orientation.rotate(pressedCenter(geometry.body[i], pressY));
    return result;
}

void SurfaceFlags::add(const GroundContact& hit, bool wheel) {
    if (!(hit.types & CoursePhysics::floorMask)) return;
    floor = true;
    if (wheel && (hit.types & 1u << 6)) panel = true;
    ramp = ramp || hit.ramp;
    wheelRamp = wheelRamp || (wheel && hit.ramp);
    rampVariant = hit.ramp ? int(hit.ramp.variant()) : -1;
    if (hit.halfPipe && hit.halfPipe.variant() == 1) panel = true;
    if (hit.jumpPad) {
        jumpPad = true;
        jumpVariant = int(hit.jumpPad.variant());
    }
}

BodyContact RigidBody::collide(const CourseQuery& course, const KartGeometry& geometry, BodyProbes& previous,
                               float pressY, std::optional<Position3> steepNormal) {
    BodyContact contact;
    Position3 low{}, high{};
    unsigned count = 0;
    float floorDepth = 0;
    for (unsigned i = 0; i < geometry.bodyCount; ++i) {
        const auto& sphere = geometry.body[i];
        const auto offset = orientation.rotate(pressedCenter(sphere, pressY));
        const auto center = position + offset;
        const auto mask = sphere.wallsOnly ? 0x4a109000u : 0xeafabdffu;
        const auto soft = sphere.wallsOnly ? SoftWalls::setApart : SoftWalls::counted;
        const auto hit = course.sphere(center, previous[i], sphere.radius, mask, soft);
        // A query that met only soft walls it sets apart still hits, with no types (805B6724).
        if ((!hit && !hit.softWall) || dropsSteepWall(steepNormal, hit)) {
            previous[i] = center;
            continue;
        }
        contact.touched = true;
        if ((hit.types & 0x4010b000u) && hit.bodyWall) {
            if (hit.bodyWall.attribute & 0x8000) contact.soft = true;
            contact.cornerPeak = std::max(contact.cornerPeak, hit.cornerStrength);
        }
        // Each hitbox overwrites the index (KartCollide::processBody), so the last one wins.
        if (hit.cannonVariant >= 0) contact.cannon = hit.cannonVariant;
        // The spheres share one collision info, so their water flags accumulate.
        contact.water |= waterFlags(hit.waterVariant);
        for (unsigned axis = 0; axis < 3; ++axis) {
            low[axis] = std::min(low[axis], hit.displacement[axis]);
            high[axis] = std::max(high[axis], hit.displacement[axis]);
        }
        if (hit.types & CoursePhysics::wallMask) {
            if (!contact.cornerPush && hit.cornerStrength > 0) {
                float side = sphere.center[0];
                if (std::abs(side) <= 10) {
                    const auto reach = rotation.rotate({1, 0, 0}) * sphere.radius;
                    const bool left = bool(course.sphere(center + reach, previous[i], sphere.radius, 0xc010b000u));
                    const bool right = bool(course.sphere(center - reach, previous[i], sphere.radius, 0xc010b000u));
                    side = int(left) - int(right);
                }
                if (side) contact.cornerPush = std::copysign(hit.cornerStrength, -side);
            }
            contact.wall = true;
            if (!(hit.types & 1u << 28) || (hit.types & 0x4010d000u)) contact.sideWall = true;
            contact.wallAttribute = hit.wallAttribute;
            contact.wallNormal = contact.wallNormal + hit.wallNormal;
        }
        contact.types |= hit.types;
        contact.surfaces.add(hit, false);
        if (hit.movement && (!contact.movement || hit.movementDepth > contact.movementDepth)) {
            contact.movementDepth = hit.movementDepth;
            contact.movement = hit.movement;
        }
        if (hit.types & CoursePhysics::floorMask) {
            contact.floor = true;
            contact.floorAttribute = hit.floorAttribute;
            contact.floorNormal = contact.floorNormal + hit.floorNormal;
            if (hit.floorDepth > floorDepth) {
                floorDepth = hit.floorDepth;
                contact.deepestFloor = hit.floorAttribute;
            }
        }
        auto outward = hit.displacement;
        normalize(outward);
        contact.arm = contact.arm + offset - outward * sphere.radius;
        ++count;
    }
    if (!count) return contact;
    contact.displacement = low + high;
    position = position + contact.displacement;
    if (contact.floor) contact.displacement = {};
    previous = centers(geometry, pressY);
    contact.arm = contact.arm * (1.f / count);
    normalize(contact.wallNormal);
    normalize(contact.floorNormal);
    const auto spin = cross(angular * angularFactor, rotation.inverseRotate(contact.arm));
    contact.velocity = rotation.rotate(spin) + external;
    if (contact.floor && drive[1] > 0) contact.velocity[1] += drive[1];
    return contact;
}

void RigidBody::applyImpulse(const BodyContact& hit, bool boosting) {
    auto normal = hit.wallNormal + hit.floorNormal;
    normalize(normal);
    const float approach = dot(hit.velocity, normal);
    if (approach >= 0) return;
    const InertiaResponse response(*this, hit.arm);
    const float mass = 1 + dot(normal, cross(response(normal), hit.arm));
    const float reaction = (-approach * (boosting ? 1.f : 1.05f)) / mass;
    auto tangent = cross(cross(normal, hit.velocity * -1.f), normal);
    normalize(tangent);
    const float limit = .01f * std::abs(reaction);
    const float friction = std::clamp((reaction * dot(hit.velocity, tangent)) / approach, -limit, limit);
    const auto impulse = normal * reaction + tangent * friction;
    if (hit.floor && drive[1] > 0 && external[1] + drive[1] < 0) external[1] += drive[1];
    const float before = external[1];
    external = external + impulse;
    if (before < 0 && external[1] > 0 && external[1] < 10) external[1] = 0;
    const auto turn = rotation.inverseRotate(response(impulse));
    angular[0] += turn[0];
    angular[2] += turn[2];
}

void RigidBody::addSpring(const SpringForce& spring, bool suppressPitch) {
    const auto arm = orientation.inverseRotate(spring.anchor - position);
    const auto twist = cross(arm, orientation.inverseRotate(spring.rotational));
    force[1] += spring.linear[1];
    if (!suppressPitch) torque[0] += twist[0];
    torque[2] += twist[2];
}

void RigidBody::applyGrip(const TireContact& tire) {
    const float approach = dot(tire.velocity, tire.normal);
    if (approach >= 0) return;
    auto tangent = cross(cross(tire.normal, tire.tireVelocity * -1.f), tire.normal);
    if (!normalize(tangent)) return;

    const InertiaResponse response(*this, tire.arm);
    const float mass = 1 + dot(tire.normal, cross(response(tire.normal), tire.arm));
    const float reaction = -approach / mass;
    const float slip = std::min(0.f, dot(tire.tireVelocity, tangent));
    const auto friction = tangent * ((reaction * slip) / approach);
    auto longitudinal = tire.forward * dot(tire.forward, friction);
    auto lateral = friction - longitudinal;
    const auto limit = [&](Position3 part, float coefficient) {
        const float magnitude = root(dot(part, part));
        normalize(part);
        return part * std::min(magnitude, coefficient * std::abs(reaction));
    };
    const auto impulse = limit(longitudinal, tire.longitudinalGrip) + limit(lateral, tire.lateralGrip);
    external = external + (impulse - tire.driveDirection * dot(impulse, tire.driveDirection));
    if (!tire.angularGrip) return;
    const auto turn = rotation.inverseRotate(response(impulse));
    angular[0] += turn[0];
    angular[2] += turn[2];
}

}  // namespace native::course
