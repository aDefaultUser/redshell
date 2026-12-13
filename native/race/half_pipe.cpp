#include "half_pipe.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

#include "physics_math.hpp"

namespace native::course {
using namespace math;
namespace {
constexpr float epsilon = std::numeric_limits<float>::epsilon();
constexpr float absent = std::numeric_limits<float>::infinity();

Position3 cross(Position3 a, Position3 b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

// EGG::Vector3f::normalise.
Position3 normalized(Position3 v) {
    const float length = dot(v, v);
    return length > epsilon ? v * (1 / root(length)) : v;
}

// VEC3_perpInPlane with normalization, as for the sticky road.
Position3 inPlane(Position3 v, Position3 normal) {
    const float along = normal[2] * v[2] + normal[0] * v[0] + normal[1] * v[1];
    return std::abs(along) == 1 ? Position3{} : normalized(cross(cross(normal, v), normal));
}

// EGG::Quatf::makeVectorRotation.
Orientation vectorRotation(Position3 from, Position3 to) {
    const float scale = root(std::max(0.f, 2 * (1 + dot(from, to))));
    if (scale <= epsilon) return {};
    const auto axis = cross(from, to) * (1 / scale);
    return {axis[0], axis[1], axis[2], .5f * scale};
}

// 0x805879A4: slerp far enough to turn 2 degrees, at most a tenth of the way.
float turnFraction(Orientation from, Orientation to) {
    const float cosine = from.x * to.x + from.y * to.y + from.z * to.z + from.w * to.w;
    const float angle = float(std::acos(double(std::clamp(cosine, -1.f, 1.f))));
    const float fraction = angle > 0 ? float(double(.0349065848f) / double(angle)) : .1f;
    return std::min(fraction, .1f);
}
}  // namespace

void HalfPipe::update(const CourseQuery& course, Kart kart) {
    if (kart.airFrames > 15 && flight) cooldown = 3;
    const bool rampNow = ramp && cooldown < 1;
    // 0x80574340 tests status +4 bit 23, set by the first collision pass without ground.
    const bool takeoff = rampBefore && kart.airFrames == 1;
    auto& body = kart.body;
    if (kart.held) {
        // Only the cooldown and the ramp memory advance.
    } else if (takeoff) {
        body.external = {};
        flight = true;
        // The attitude that later turns the velocity, seen from the body, back to forward.
        const auto local = body.rotation.inverseRotate(normalized(body.velocity));
        attitude = vectorRotation(local, {0, 0, 1});
        anchor = body.position;
        probe(course, kart, false);
    } else if (flight) {
        const auto forward = body.rotation.rotate({0, 0, 1});
        const auto target = vectorRotation(forward, normalized(body.velocity)) * body.rotation * attitude;
        body.rotation = slerp(body.rotation, target, turnFraction(body.rotation, target));
        body.orientation = body.rotation;
        probe(course, kart, false);
    } else if (ramp) {
        probe(course, kart, true);
    } else {
        onlyHalfPipeWall = false;
    }
    cooldown = std::max(0, cooldown - 1);
    rampBefore = rampNow;
}

// 0x805752E8. Three spheres hang below the kart center: a floor sphere of 150 and, in the air, a
// half-pipe wall sphere of 50 and one of 100. Each sweeps up from 200 above the last anchor
// unless the floor sphere is already touching. A hit on the 100 sphere puts the kart one clearance
// above the wall point it touched, eases the up vector a fifth of the way to the wall normal and
// moves the drive direction into the new up plane. On the ramp only the 100 sphere runs, against
// type 28 while climbing and against nothing while descending.
void HalfPipe::probe(const CourseQuery& course, Kart& kart, bool onRamp) {
    auto& body = kart.body;
    const bool descending = onRamp && body.velocity[1] < 0;
    std::uint32_t mask = flight ? 0x90002000u : descending ? 0u : 0x10000000u;
    onlyHalfPipeWall = false;
    const auto up = body.rotation.rotate({0, 1, 0});
    const auto center = body.position + up * -kart.clearance;
    const Position3 previous{anchor[0], anchor[1] + 200, anchor[2]};
    const auto floor = course.sphere(center, previous, 150, 0x20e80dffu);
    const auto from = floor ? Position3{absent, absent, absent} : previous;
    if (flight && !course.sphere(center, from, 50, mask)) mask |= 0xc010b000u;
    const auto wall = mask ? course.sphere(center, from, 100, mask) : GroundContact{};
    if (flight) held = bool(wall);
    if (wall) {
        onlyHalfPipeWall = !(wall.types & ~0x10000000u);
        body.up = body.up + (wall.wallNormal - body.up) * .2f;
        kart.smoothedUp = body.up;
        auto position = (center + wall.displacement) + wall.wallNormal * -100.f;
        position = position + up * kart.clearance;
        position[1] += kart.hopHeight;
        body.position = anchor = position;
        kart.driveDirection = inPlane(kart.driveDirection, body.up);
    }
}

bool HalfPipe::end() {
    const bool active = flight;
    flight = onlyHalfPipeWall = held = false;
    return active;
}

}  // namespace native::course
