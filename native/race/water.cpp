#include "water.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

#include "dynamics.hpp"
#include "physics_math.hpp"

namespace native::course {
using namespace math;
namespace {
constexpr float epsilon = std::numeric_limits<float>::epsilon();
constexpr std::uint8_t currentType = 3;  // KMP AREA type of a water current

Position3 cross(Position3 a, Position3 b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

// EGG::Vector3f::normalise: scale by the reciprocal length, leave short vectors as they are.
Position3 unit(Position3 v) {
    const float lengthSquared = dot(v, v);
    return lengthSquared > epsilon ? v * (1 / root(lengthSquared)) : v;
}

// VEC3_perpInPlane (0x805AE9EC) with normalization. A vector along the normal has no direction
// in the plane.
Position3 inPlane(Position3 v, Position3 normal) {
    if (std::abs(dot(normal, v)) == 1) return {};
    return unit(cross(cross(normal, v), normal));
}

// 0x805AEAD8 with world up: the horizontal perpendicular, zero for a vertical direction.
Position3 across(Position3 direction) {
    constexpr Position3 up{0, 1, 0};
    return dot(up, direction) == 1 ? Position3{} : unit(cross(up, direction));
}

// The plane through point with the given normal (0x805AEF6C) holds position on its inner side
// (0x805AF0F0) when the signed distance is not positive.
bool behind(Position3 point, Position3 normal, Position3 position) {
    const float offset = -dot(normal, point);
    return offset + dot(normal, position) <= 0;
}

Position3 point(race::Vec3 v) { return {v.x, v.y, v.z}; }
}  // namespace

std::uint8_t waterFlags(int variant) {
    if (variant < 0) return 0;
    if (variant == 1) return wetWater | verticalWater;
    if (variant == 2 || variant == 3) return wetWater | additiveWater;
    return wetWater;
}

WaterCourse::WaterCourse(const race::CourseRoute& course, unsigned courseId)
    : routes(course.objectRoutes), slowAir(courseId == 15) {
    constexpr float degrees = 0.0174532924f;
    for (const auto& source : course.areas) {
        auto& area = areas.emplace_back();
        area.type = source.type;
        area.priority = source.priority;
        area.cap = std::int16_t(source.setting2);
        area.route = source.route == 255 ? -1 : int(source.route);
        // Only boxes and cylinders get a shape. Others are skipped by every search.
        area.valid = source.shape <= 1;
        if (!area.valid) continue;
        area.cylinder = source.shape == 1;
        area.position = point(source.position);
        const Position3 scale = point(source.scale);
        if (area.cylinder) {
            area.halfWidth = 5000.f * scale[0];
            area.height = 5000.f * scale[1];
            area.halfDepth = 5000.f * scale[2];
            area.radiusSquared = area.halfWidth * area.halfWidth;
            area.bound = area.radiusSquared + area.halfDepth * area.halfDepth;
            area.depthRatio = scale[0] / scale[2];
        } else {
            area.halfWidth = .5f * (10000.f * scale[0]);
            area.height = 10000.f * scale[1];
            area.halfDepth = .5f * (10000.f * scale[2]);
            area.bound = (area.halfWidth * area.halfWidth + area.halfDepth * area.halfDepth) + area.height * area.height;
        }
        const Position3 angles = point(source.rotation);
        const auto rotation =
            Orientation::fromRollPitchYaw(degrees * angles[0], degrees * angles[1], degrees * angles[2]);
        area.right = rotation.rotate({1, 0, 0});
        area.up = rotation.rotate({0, 1, 0});
        area.forward = rotation.rotate({0, 0, 1});
        if (area.type == currentType) ++currents;
    }
    // Highest priority first, file order among equals.
    for (unsigned i = 0; i < areas.size(); ++i)
        if (areas[i].valid) byPriority.push_back(i);
    std::stable_sort(byPriority.begin(), byPriority.end(),
                     [&](unsigned a, unsigned b) { return areas[a].priority > areas[b].priority; });
}

bool WaterCourse::Area::contains(Position3 at) const {
    const auto away = position - at;
    if (!(dot(away, away) <= bound)) return false;
    const auto local = at - position;
    const float y = dot(local, up);
    if (cylinder) {
        if (!(y <= height)) return false;
        const float z = depthRatio * dot(local, forward), x = dot(local, right);
        return x * x + z * z <= radiusSquared;
    }
    if (height < y || y < 0) return false;
    const float x = dot(local, right);
    if (halfWidth < x || x < -halfWidth) return false;
    const float z = dot(local, forward);
    return !(halfDepth < z || z < -halfDepth);
}

int WaterCourse::find(Position3 position, int last) const {
    const bool kept = last >= 0 && std::size_t(last) < areas.size();
    if (kept) {
        const auto& area = areas[unsigned(last)];
        if (area.valid && area.type == currentType && area.contains(position)) return last;
    }
    for (const unsigned i : byPriority) {
        if (kept && int(i) == last) continue;
        if (areas[i].type == currentType && areas[i].contains(position)) return int(i);
    }
    return -1;
}

const race::ObjectRoute* WaterCourse::route(int area) const {
    const int index = areas[unsigned(area)].route;
    return index >= 0 && std::size_t(index) < routes.size() ? &routes[unsigned(index)] : nullptr;
}

void WaterCurrent::reset() { *this = {}; }

void WaterCurrent::clearVelocity() {
    persistent = {};
    additive = vertical = false;
}

// 0x80593E18: the segment's direction, recomputed only when the segment changes, at the speed of
// its first point. The second setting of its end point turns it a quarter about world up, one
// way for 1 and the other for 2.
void WaterCurrent::setDirection(int segment) {
    if (computedSegment == segment) return;
    const auto& points = route->points;
    const auto index = std::size_t(segment);
    speed = float(points[index].setting1);
    if (index + 1 < points.size()) {
        flow = unit(point(points[index + 1].position) - point(points[index].position));
        const auto turn = points[index + 1].setting2;
        if (turn == 1)
            flow = across(flow) * -1.f;
        else if (turn == 2)
            flow = across(flow);
    }
    computedSegment = segment;
}

// 0x8059345C: whether position lies between the planes through the ends of the segment starting
// at from + offset. The start plane faces the previous point, or away from the end on the first
// segment, and the end plane faces along the segment.
std::optional<WaterCurrent::Hit> WaterCurrent::test(int from, int offset, Position3 position) const {
    const int count = int(route->points.size());
    const int first = from + offset, previous = first - 1;
    if (first < 0 || first >= count || first + 1 >= count) return {};
    const auto start = point(route->points[unsigned(first)].position);
    const auto end = point(route->points[unsigned(first) + 1].position);
    auto outward = unit(start - end);
    const auto along = outward * -1.f;
    if (previous >= 0) outward = unit(point(route->points[unsigned(previous)].position) - start);
    if (!behind(start, outward, position) || !behind(end, along, position)) return {};
    return Hit{first, start, along};
}

// 0x80593DBC with the distance from the segment's line (0x80593310): the first segment closer
// than 3000, then only a strictly closer one, becomes current.
void WaterCurrent::accept(const Hit& hit, Position3 position) {
    const auto offset = position - hit.start;
    const float length = root(dot(offset, offset));
    const float along = std::abs(dot(offset, hit.along));
    const float remaining = length * length - along * along;
    const float distance = remaining > 0 ? root(remaining) : 0;
    if ((best >= 0 || distance >= 3000) && best <= distance) return;
    currentSegment = trackedSegment = hit.segment;
    best = distance;
    setDirection(hit.segment);
}

void WaterCurrent::updateArea(const WaterCourse& course, Position3 position) {
    const int previous = currentArea;
    currentArea = course.find(position, previous);
    if (currentArea < 0) {
        currentSegment = computedSegment = -1;
        flow = {};
        return;
    }
    if (previous != currentArea) {
        // A new area forgets its segment. A two-point route has only the one.
        best = -1;
        currentSegment = computedSegment = -1;
        flow = {};
        speed = 0;
        route = course.route(currentArea);
        if (route && route->points.size() < 3) {
            currentSegment = 0;
            if (route->points.size() == 2) setDirection(0);
        } else {
            scanSegment = trackedSegment = 0;
        }
        limit = course.cap(currentArea);
    }
    if (!route || route->points.size() < 3) return;
    // The scan (0x80593138) tests one segment per update in turn.
    if (const auto hit = test(scanSegment, 0, position)) accept(*hit, position);
    if (++scanSegment >= int(route->points.size()) - 1) scanSegment = 0;
    // The tracker (0x80593814) keeps the current segment, or tries the next, then the previous.
    if (currentSegment < 0) return;
    if (const auto hit = test(trackedSegment, 0, position)) {
        accept(*hit, position);
        return;
    }
    best = -1;
    if (const auto next = test(trackedSegment, 1, position))
        accept(*next, position);
    else if (const auto back = test(trackedSegment, -1, position))
        accept(*back, position);
}

void WaterCurrent::apply(const WaterCourse& course, const FloorContacts& contacts, Position3 smoothedUp,
                         bool detached, Position3& dynamic) {
    // The most recent floor sets both status bits. Without a floor they keep their values.
    if (contacts.floors) {
        additive = contacts.lastWater & additiveWater;
        vertical = contacts.lastWater & verticalWater;
    }
    bool decay = detached || !contacts.wet;
    if (!decay) {
        const auto drift = inPlane(flow, smoothedUp);
        if (!additive) {
            // 0x805A014C: ease 0.2 of the way toward the current scaled by the wet share.
            const float share = float(contacts.wet) / float(contacts.floors);
            const Position3 target{(speed * drift[0]) * share, (speed * drift[1]) * share,
                                   (speed * drift[2]) * share};
            persistent = persistent + (target - persistent) * .2f;
            dynamic = persistent;
        } else {
            // 0x805A01CC: add the current, then limit the length to the area's cap. A vanishing
            // sum leaves the dynamics vector as it was.
            persistent = persistent + drift * speed;
            const float lengthSquared = dot(persistent, persistent);
            if (lengthSquared > epsilon) {
                const float length = root(lengthSquared);
                persistent = persistent * (1 / length);
                persistent = persistent * (limit < length ? limit : length);
                dynamic = persistent;
            }
        }
    }
    if (decay) {
        // 0x805A02B8: no vertical part, 0.7 on dry floor, and in the air 1, or 0.5 on vertical
        // water, or 0.3 for an additive current on course 15.
        float air = vertical ? .5f : 1.f;
        if (course.slowAdditiveAir() && additive) air = .3f;
        const float factor = contacts.floors ? .7f : air;
        persistent = {persistent[0] * factor, 0, persistent[2] * factor};
        dynamic = persistent;
    }
    // Vertical water also drives the dynamics' vertical speed from the current direction.
    if (vertical) dynamic[1] = inPlane(flow, smoothedUp)[1] * 50;
}

}  // namespace native::course
