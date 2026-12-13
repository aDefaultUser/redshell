#include "course_physics.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <string>

#include "physics_math.hpp"
#include "table_trig.hpp"

namespace native::course {
using namespace math;
namespace {
Position3 cross(Position3 a, Position3 b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

bool finite(Position3 v) { return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]); }

// A prism stores one vertex, three edge normals and the distance from that
// vertex to the opposite edge. Recover a far corner, collapsing parallel
// edges of unused faces to the base vertex.
Position3 corner(Position3 base, Position3 normal, Position3 edge, Position3 opposite, float height) {
    const auto tangent = cross(normal, edge);
    const float divisor = project(tangent, opposite);
    if (divisor == 0) return base;
    const auto result = base + tangent * (height / divisor);
    return finite(result) ? result : base;
}

// The offset of the prism ID list for the octree cell containing a point,
// given relative to the grid origin, or zero outside the grid.
std::size_t cellList(BytesView tree, Position3 local, const std::array<std::uint32_t, 3>& bounds, unsigned shift,
                     unsigned yShift, unsigned zShift) {
    std::uint32_t cell[3];
    for (int i = 0; i < 3; ++i) {
        if (!(local[i] >= 0 && local[i] < float(bounds[i]))) return 0;
        cell[i] = static_cast<std::uint32_t>(local[i]);
    }
    auto index = (cell[0] >> shift) | ((cell[1] >> shift) << yShift) | ((cell[2] >> shift) << zShift);
    std::size_t node = 0;
    for (;;) {
        auto link = word(tree, node + std::size_t(index) * 4);
        if (link & 0x80000000u) return node + (link & 0x7fffffffu) + 2;
        if (!shift || !link) throw std::invalid_argument("Invalid course octree link");
        node += link;
        --shift;
        index = ((cell[0] >> shift) & 1) | (((cell[1] >> shift) & 1) << 1) | (((cell[2] >> shift) & 1) << 2);
    }
}

// The twisted road's sphere query (80815D64) in course offsets from its route position, which
// it neither rotates nor scales. Its floor is a road 4000 wide that rolls about an axis 1000
// above it and pushes straight up. Walls are type 12: the two sides, or between them a post of
// radius 227 at the middle that rolls with the central section.
template <class Record>
void twistedContacts(const Platform& road, const ObjectClock& clock, Position3 center, float radius,
                     std::uint32_t mask, const Record& record) {
    constexpr float halfLength = 7500, halfWidth = 2000, axisHeight = 1000;
    const auto local = center - road.origin();
    if (std::abs(local[2]) > halfLength || std::abs(local[0]) > 2 * halfWidth) return;
    const float roll = road.roadTwist(local[2], clock);
    const auto [x, y, z] = local;
    if (mask & (1u << 12)) {
        const auto [s, c] = trig::sinCosIndex(trig::indexPerRadian * roll);
        const float lift = s * (y - axisHeight);
        // Both side normals keep +s in Y, so they are not quite perpendicular to the rolled road.
        if (const float left = radius + (lift - c * (x + halfWidth)); left > 0) {
            record(12, left, Position3{c, s, 0}, Position3{left * c, left * s, 0});
        } else if (const float right = radius - (lift - c * (x - halfWidth)); right > 0) {
            record(12, right, Position3{-c, s, 0}, Position3{-right * c, right * s, 0});
        } else {
            const auto [ps, pc] = trig::sinCosIndex(trig::indexPerRadian * road.postTwist(clock));
            const float along = x * ps + (y - axisHeight) * pc;
            const Position3 radial{x - ps * along, y - (pc * along + axisHeight), z};
            const float lengthSquared = radial[2] * radial[2] + (radial[0] * radial[0] + radial[1] * radial[1]);
            if (const float depth = (227.f + radius) - root(lengthSquared); depth > 0) {
                const float scale = lengthSquared > 0 ? inverseRoot(lengthSquared) : 1;
                const auto normal = radial * scale;
                record(12, depth, normal, normal * depth);
            }
        }
    }
    if (mask & 1) {
        const auto [s, c] = trig::sinCosIndex(trig::indexPerRadian * roll);
        const float offset = -axisHeight;
        if (const float depth = offset + ((radius + -x * s) + c * (-y - offset)); depth > 0) {
            // Variant 2, and trickable in the middle 0.6 of the road.
            const std::uint16_t attribute = std::abs(double(z)) < .6 * double(halfLength) ? 0x2040 : 0x0040;
            record(attribute, depth, Position3{s, c, 0}, Position3{0, depth, 0});
        }
    }
}
}  // namespace

std::string objectCollisionFile(std::uint16_t objectId, std::uint16_t firstSetting) {
    switch (objectId) {
        case 203: return "wlwallgc.kcl";
        case 319: return "wldokangc.kcl";
        case 535: return "mdush.kcl";
        case 537: return "democol.kcl";
        // Only the initial, intact mesh of each volcano platform is used.
        case 508: return "volcanopiece" + std::to_string(firstSetting) + ".kcl";
        default: return {};
    }
}

CoursePhysics::Grid CoursePhysics::readGrid(BytesView kcl) {
    const auto vertices = word(kcl, 0), normals = word(kcl, 4), index = word(kcl, 8), nodes = word(kcl, 12);
    const std::size_t first = std::size_t(index) + 16;
    if (vertices < 60 || vertices >= normals || normals >= first || first >= nodes || nodes > kcl.size() ||
        (normals - vertices) % 12 || (nodes - first) % 16)
        throw std::invalid_argument("Invalid course collision tables");

    Grid grid;
    grid.thickness = scalar(kcl, 16);
    grid.origin = vector(kcl, 20);
    grid.cellShift = word(kcl, 44);
    grid.yShift = word(kcl, 48);
    grid.zShift = word(kcl, 52);
    if (!(grid.thickness > 0) || grid.cellShift > 31 || grid.yShift > 31 || grid.zShift > 31)
        throw std::invalid_argument("Invalid course collision grid");
    for (unsigned i = 0; i < 3; ++i) {
        grid.bounds[i] = 0u - word(kcl, 32 + i * 4);
        if (!std::has_single_bit(grid.bounds[i])) throw std::invalid_argument("Invalid course grid bounds");
    }

    grid.prisms.reserve((nodes - first) / 16);
    for (auto at = first; at < nodes; at += 16) {
        auto read = [&](unsigned field) {
            const std::size_t start = field == 4 ? vertices : normals, end = field == 4 ? normals : first;
            const auto id = half(kcl, at + field);
            if (id >= (end - start) / 12) throw std::invalid_argument("Invalid prism vector index");
            return vector(kcl, start + id * 12);
        };
        grid.prisms.push_back(
            {read(4), read(6), {read(8), read(10), read(12)}, scalar(kcl, at), half(kcl, at + 14)});
    }
    grid.tree.assign(kcl.begin() + nodes, kcl.end());
    return grid;
}

// Some courses ship placeholder object files (Retro 57/2's VolcanoRock1.kcl is 106 bytes), which
// the object then goes without, as fixed objects do.
std::optional<CoursePhysics::Grid> CoursePhysics::objectGrid(BytesView kcl) {
    try {
        return readGrid(kcl);
    } catch (const std::invalid_argument&) {
        return std::nullopt;
    }
}

CoursePhysics::RouteRotation::RouteRotation(Position3 degrees) {
    for (unsigned i = 0; i < 3; ++i) {
        const float angle = degrees[i] * (std::numbers::pi_v<float> / 180);
        sine[i] = std::sin(angle);
        cosine[i] = std::cos(angle);
    }
}

Position3 CoursePhysics::RouteRotation::rotate(Position3 v) const {
    v = {v[0], cosine[0] * v[1] - sine[0] * v[2], sine[0] * v[1] + cosine[0] * v[2]};
    v = {cosine[1] * v[0] + sine[1] * v[2], v[1], cosine[1] * v[2] - sine[1] * v[0]};
    return {cosine[2] * v[0] - sine[2] * v[1], sine[2] * v[0] + cosine[2] * v[1], v[2]};
}

Position3 CoursePhysics::RouteRotation::unrotate(Position3 v) const {
    v = {cosine[2] * v[0] + sine[2] * v[1], cosine[2] * v[1] - sine[2] * v[0], v[2]};
    v = {cosine[1] * v[0] - sine[1] * v[2], v[1], sine[1] * v[0] + cosine[1] * v[2]};
    return {v[0], cosine[0] * v[1] + sine[0] * v[2], cosine[0] * v[2] - sine[0] * v[1]};
}

CoursePhysics::CoursePhysics(BytesView kcl, const CourseObjects& objects)
    : course(readGrid(kcl)), analytic(objects.analytic), belts(objects.belts) {
    for (const auto& object : objects.fixed) addObject(object);
    for (const auto& bridge : objects.bridges) {
        Bridge placed;
        for (unsigned i = 0; i < placed.stages.size(); ++i) placed.stages[i] = readGrid(bridge.kcl[i]);
        placed.position = bridge.position;
        // Object rotations are kept in radians. The tilt replaces only the Z rotation.
        placed.radians = bridge.rotationDegrees * (std::numbers::pi_v<float> / 180);
        placed.negative = bridge.rotationDegrees[1] < 0;
        placed.tilt = bridge.settings[0];
        placed.travel = bridge.settings[1];
        placed.raised = bridge.settings[2];
        placed.lowered = bridge.settings[3];
        if (placed.travel < 0 || placed.raised < 0 || placed.lowered < 0)
            throw std::invalid_argument("Invalid bridge timing");
        bridges.push_back(std::move(placed));
    }
    poses.resize(bridges.size());
    for (const auto& [platform, file] : objects.platforms) {
        if (platform.kind() == Platform::Kind::twistedWay)
            twistedWays.push_back(platform);
        else if (auto grid = objectGrid(file))
            movingMeshes.push_back({std::move(*grid), platform, RouteRotation(platform.rotationDegrees()), {}});
    }
    for (const auto& mushroom : objects.kinoko) {
        auto grid = objectGrid(mushroom.kcl);
        if (!grid) continue;
        const KinokoMotion motion(mushroom);
        kinoko.push_back({mushroom, std::move(*grid), motion, ObjectFrame::make(motion.radians(), motion.position())});
    }
    advance({});
}

void CoursePhysics::advance(const ObjectClock& clock) {
    objectClock = clock;
    tiltBridges(clock.raceTimer);
    for (auto& mesh : movingMeshes) mesh.position = mesh.platform.position(clock);
    updateKinoko(clock.updates);
}

// ObjTownBridge's update (0x80809774): raise linearly from level over the travel duration, hold,
// lower again and hold level, all on the race manager's counter. Below 10 degrees of tilt the
// flattest collision file applies, below 30 the middle one and above that the steepest.
void CoursePhysics::tiltBridges(std::int32_t counter) {
    for (std::size_t i = 0; i < bridges.size(); ++i) {
        auto& bridge = bridges[i];
        const std::int32_t period = 2 * bridge.travel + bridge.raised + bridge.lowered;
        // A bridge with no travel or holds (3DS Toad Circuit) stays level at phase zero.
        const std::int32_t phase = period > 0 ? counter % period : 0;
        const std::int32_t sign = bridge.negative ? -1 : 1;
        float tilt = 0;
        if (phase < bridge.travel)
            tilt = (bridge.tilt * float(sign * phase)) / float(bridge.travel);
        else if (phase < bridge.travel + bridge.raised)
            tilt = bridge.tilt * float(sign);
        else if (phase < 2 * bridge.travel + bridge.raised)
            tilt = (bridge.tilt * float(sign * (bridge.travel - (phase - bridge.travel - bridge.raised)))) /
                   float(bridge.travel);
        tilt = std::clamp(tilt, -45.f, 45.f);
        const float steepness = std::abs(tilt);
        bridge.stage = steepness > 30 ? 2 : steepness > 10 ? 1 : 0;
        bridge.radians[2] = (std::numbers::pi_v<float> * tilt) / 180;

        // EGG::Matrix34f::makeRT with the table sine and cosine.
        const auto table = [](float radians) { return sinCosIndex(radians * (128 / std::numbers::pi_v<float>)); };
        const auto [sx, cx] = table(bridge.radians[0]);
        const auto [sy, cy] = table(bridge.radians[1]);
        const auto [sz, cz] = table(bridge.radians[2]);
        bridge.rotation = {cy * cz, sx * sy * cz - cx * sz, cx * cz * sy + sx * sz,
                           cy * sz, cx * cz + sx * sy * sz, cx * sz * sy - sx * cz,
                           -sy,     sx * cy,                cx * cy};
        const auto& m = bridge.rotation;
        const float determinant = m[0] * m[4] * m[8] + m[1] * m[5] * m[6] + m[2] * m[3] * m[7] -
                                  m[6] * m[4] * m[2] - m[3] * m[1] * m[8] - m[0] * m[7] * m[5];
        const float scale = 1 / determinant;
        bridge.inverse = {(m[4] * m[8] - m[7] * m[5]) * scale,  -(m[1] * m[8] - m[7] * m[2]) * scale,
                          (m[1] * m[5] - m[4] * m[2]) * scale,  -(m[3] * m[8] - m[6] * m[5]) * scale,
                          (m[0] * m[8] - m[6] * m[2]) * scale,  -(m[0] * m[5] - m[3] * m[2]) * scale,
                          (m[3] * m[7] - m[6] * m[4]) * scale,  -(m[0] * m[7] - m[6] * m[1]) * scale,
                          (m[0] * m[4] - m[3] * m[1]) * scale};
        poses[i] = {tilt, std::min(89.f, (89 * steepness) / 45), bridge.radians};
    }
}

// Each update moves the pose, and the next query rebuilds the collision frame from it (0x8081AD6C
// through 0x8082128C). Going back in time replays from the placement.
void CoursePhysics::updateKinoko(std::uint32_t updates) {
    if (updates < kinokoUpdates) {
        for (auto& mushroom : kinoko) mushroom.motion = KinokoMotion(mushroom.placement);
        kinokoUpdates = 0;
    }
    if (updates == kinokoUpdates) return;
    for (auto& mushroom : kinoko) {
        for (auto i = kinokoUpdates; i < updates; ++i) mushroom.motion.update();
        mushroom.frame = ObjectFrame::make(mushroom.motion.radians(), mushroom.motion.position());
    }
    kinokoUpdates = updates;
}

Position3 CoursePhysics::ObjectMesh::local(Position3 world) const {
    const auto v = rotation.unrotate(world - position);
    return {v[0] / scale[0], v[1] / scale[1], v[2] / scale[2]};
}

// Keep each object's own grid and transform its faces into course space once.
// Plane and edge normals take the inverse scale, and only scaling changes a
// prism's height. Malformed faces and empty placeholder files are skipped.
void CoursePhysics::addObject(const ObjectCollision& object) {
    const auto kcl = object.kcl;
    const auto scale = object.scale;
    if (kcl.size() < 60 || !(scale[0] > 0 && scale[1] > 0 && scale[2] > 0)) return;
    const std::size_t vertices = word(kcl, 0), normals = word(kcl, 4), index = word(kcl, 8), nodes = word(kcl, 12);
    const std::size_t first = index + 16;
    if (vertices < 60 || vertices >= normals || normals >= first || first >= nodes || nodes > kcl.size() ||
        (normals - vertices) % 12 || (nodes - first) % 16)
        return;
    ObjectMesh mesh{object.position, scale, RouteRotation(object.rotationDegrees), vector(kcl, 20), {}, word(kcl, 44),
                    word(kcl, 48), word(kcl, 52), scalar(kcl, 16), {kcl.begin() + nodes, kcl.end()},
                    objectPrisms.size(), (nodes - first) / 16};
    if (!(mesh.thickness > 0) || mesh.cellShift > 31 || mesh.yShift > 31 || mesh.zShift > 31) return;
    for (unsigned i = 0; i < 3; ++i) {
        mesh.bounds[i] = 0u - word(kcl, 32 + i * 4);
        if (!std::has_single_bit(mesh.bounds[i])) return;
    }

    const auto place = [&](Position3 v) {
        return object.position + mesh.rotation.rotate({v[0] * scale[0], v[1] * scale[1], v[2] * scale[2]});
    };
    // Rotation keeps unit normals, so only scaled objects normalize them again.
    const bool scaled = scale[0] != 1 || scale[1] != 1 || scale[2] != 1;
    const auto orient = [&](Position3 v) {
        v = mesh.rotation.rotate({v[0] / scale[0], v[1] / scale[1], v[2] / scale[2]});
        const float length = scaled ? std::sqrt(dot(v, v)) : 0;
        return length > 0 ? v * (1 / length) : v;
    };

    for (auto at = first; at < nodes; at += 16) {
        auto& prism = objectPrisms.emplace_back();
        std::array<Position3, 5> v{};  // vertex, plane normal and three edge normals
        bool valid = true;
        for (unsigned i = 0; i < v.size() && valid; ++i) {
            const std::size_t start = i ? normals : vertices, end = i ? first : normals;
            const auto id = half(kcl, at + 4 + 2 * i);
            valid = id < (end - start) / 12;
            if (valid) v[i] = vector(kcl, start + std::size_t(id) * 12);
        }
        const float height = scalar(kcl, at);
        if (!valid || !(height > 0) || !std::isfinite(height)) continue;
        const auto a = place(v[0]), b = place(corner(v[0], v[1], v[2], v[4], height));
        Prism placed{a, orient(v[1]), {orient(v[2]), orient(v[3]), orient(v[4])}, height, half(kcl, at + 14)};
        if (scaled) placed.height = project(b - a, placed.edge[2]);
        if (placed.height > 0 && finite(a) && finite(b)) prism = placed;
    }
    meshes.push_back(std::move(mesh));
}

float CoursePhysics::penetration(const Prism& p, Position3 center, Position3 movement, float radius,
                                 bool stationary, float limit) const {
    const auto local = center - p.origin;
    const float d[]{project(local, p.edge[0]), project(local, p.edge[1]), project(local, p.edge[2]) - p.height};
    if (d[0] >= radius || d[1] >= radius || d[2] >= radius) return 0;
    const float plane = project(local, p.normal), depth = radius - plane;
    if (!(depth > 0 && depth < limit)) return 0;
    if (!stationary && ((1u << (p.attribute & 31)) & 0x05070000u) && project(movement, p.normal) > 0) return 0;

    const int first = d[0] > d[1] ? (d[0] > d[2] ? 0 : 2) : (d[1] > d[2] ? 1 : 2);
    if (d[first] <= 0) {
        if (!stationary && plane < 0 && project(local - movement, p.normal) < 0) return 0;
        return depth;
    }

    // Edge planes overlap at a vertex. Solve the two-plane intersection only
    // if the closest point on the leading edge falls beyond that vertex.
    const int next = (first + 1) % 3, last = (first + 2) % 3;
    const int second = d[next] > d[last] ? next : last;
    const float cosine = project(p.edge[first], p.edge[second]);
    float lateral = d[first] * d[first];
    if (cosine * d[first] <= d[second]) {
        const int i = second == next ? first : second, j = (i + 1) % 3;
        const float a = (cosine * d[j] - d[i]) / (cosine * cosine - 1);
        const float b = d[j] - a * cosine;
        lateral = squared(p.edge[i] * a + p.edge[j] * b);
        if (stationary && lateral > plane * plane) return 0;
    } else if (stationary && d[first] > plane) {
        return 0;
    }
    const float remaining = radius * radius - lateral;
    if (!(remaining > 0 && remaining >= plane * plane) || (!stationary && project(local - movement, p.normal) < 0))
        return 0;
    return root(remaining) - plane;
}

// Merges contacts into one query's result as Field::ColInfo and the collision entry list do.
// Floor and wall pushes widen one box, the deepest floor and wall keep their normals, and the
// deepest face of each type that KartCollide looks up on its own is kept alongside.
class CoursePhysics::Accumulator {
public:
    Accumulator(GroundContact& result, SoftWalls soft) : hit(result), setApart(soft == SoftWalls::setApart) {}

    void add(std::uint16_t attribute, float depth, Position3 normal, Position3 push) {
        if (setApart && (attribute & softWallBit)) {
            auto& soft = hit.softWall;
            widen(soft.low, soft.high, push, push);
            if (depth > soft.depth) soft.depth = depth, soft.normal = normal;
            return;
        }
        const unsigned type = 1u << (attribute & 31);
        hit.types |= type;
        keep(hit.ramp, type == 1u << 7, depth, attribute);
        keep(hit.jumpPad, type == 1u << 8, depth, attribute);
        keep(hit.halfPipe, type == 1u << 19, depth, attribute);
        keep(belt, type == 1u << 21, depth, attribute);
        keep(audience, type == audienceMask, depth, attribute);
        keep(cannon, type == cannonMask, depth, attribute);
        if (!(type & (floorMask | wallMask))) return;
        widen(hit.low, hit.high, push, push);
        if ((type & floorMask) && depth > hit.floorDepth) {
            hit.floorDepth = depth;
            hit.floorNormal = normal;
            hit.floorAttribute = attribute;
        }
        if ((type & wallMask) && hit.wallDepth > 0) {
            const float angle = 1 - project(hit.wallNormal, normal);
            hit.cornerStrength = std::clamp(angle, hit.cornerStrength, 1.f);
        }
        if ((type & wallMask) && depth > hit.wallDepth) {
            hit.wallDepth = depth;
            hit.wallNormal = normal;
            hit.wallAttribute = attribute;
        }
    }

    // A mushroom's contacts, gathered in its own frame, enter course space as
    // ColInfo::transformInfo merges them (0x807C26AC): the box corners and normals turn with the
    // frame, and the deepest of each kind is kept.
    void merge(const Accumulator& local, const ObjectFrame& frame) {
        const auto& part = local.hit;
        if (part.softWall) {
            auto& soft = hit.softWall;
            widen(soft.low, soft.high, frame.rotate(part.softWall.low), frame.rotate(part.softWall.high));
            if (part.softWall.depth > soft.depth) soft.depth = part.softWall.depth, soft.normal = frame.rotate(part.softWall.normal);
        }
        if (!part) return;
        hit.types |= part.types;
        for (auto [mine, theirs] : {std::pair{&hit.ramp, &part.ramp}, {&hit.jumpPad, &part.jumpPad},
                                    {&hit.halfPipe, &part.halfPipe}, {&belt, &local.belt},
                                    {&audience, &local.audience}, {&cannon, &local.cannon}})
            keep(*mine, true, theirs->depth, theirs->attribute);
        if (!(part.types & (floorMask | wallMask))) return;
        widen(hit.low, hit.high, frame.rotate(part.low), frame.rotate(part.high));
        if (part.floorDepth > hit.floorDepth) {
            hit.floorDepth = part.floorDepth;
            hit.floorNormal = frame.rotate(part.floorNormal);
            hit.floorAttribute = part.floorAttribute;
        }
        if (part.wallDepth > hit.wallDepth) {
            hit.wallDepth = part.wallDepth;
            hit.wallNormal = frame.rotate(part.wallNormal);
            hit.wallAttribute = part.wallAttribute;
        }
        hit.cornerStrength = std::max(hit.cornerStrength, part.cornerStrength);
    }

    // The single-type lookups that the result carries as indices rather than faces.
    void finish(const Belts& belts, Position3 center, std::int32_t raceTimer) {
        hit.displacement = hit.low + hit.high;
        if (audience) hit.audienceZone = int(audience.variant());
        if (cannon) hit.cannonVariant = int(cannon.variant());
        if (belt) {
            hit.beltDepth = belt.depth;
            hit.belt = belts.velocity(belt.variant(), center, raceTimer);
        }
    }

private:
    static constexpr std::uint16_t softWallBit = 0x8000;
    GroundContact& hit;
    bool setApart;
    ClosestFace belt, audience, cannon;

    static void keep(ClosestFace& closest, bool matches, float depth, std::uint16_t attribute) {
        if (matches && depth > closest.depth) closest = {depth, attribute};
    }
    static void widen(Position3& low, Position3& high, Position3 a, Position3 b) {
        for (unsigned i = 0; i < 3; ++i) {
            low[i] = std::min(low[i], std::min(a[i], b[i]));
            high[i] = std::max(high[i], std::max(a[i], b[i]));
        }
    }
};

GroundContact CoursePhysics::sphere(Position3 center, Position3 previous, float radius, std::uint32_t mask,
                                    SoftWalls soft) const {
    GroundContact hit;
    Accumulator result(hit, soft);
    const bool stationary = std::isinf(previous[1]);
    const auto movement = stationary ? Position3{} : center - previous;
    // A face is tested where the query sits in its own grid's coordinates, at that grid's scale.
    // Its contact goes into the result with the face normal in course space.
    const auto test = [&](Accumulator& into, const Prism& p, float limit, Position3 at, Position3 motion,
                          Position3 normal, float size, float scale) {
        if (!(mask & (1u << (p.attribute & 31)))) return;
        const float depth = penetration(p, at, motion, size, stationary, limit) * scale;
        if (depth > 0) into.add(p.attribute, depth, normal, normal * depth);
    };
    const auto search = [](const auto& tree, Position3 local, const auto& grid) {
        return cellList(tree, local - grid.origin, grid.bounds, grid.cellShift, grid.yShift, grid.zShift);
    };

    if (const auto list = search(course.tree, center, course)) {
        for (auto node = list; auto id = half(course.tree, node); node += 2) {
            if (id > course.prisms.size()) throw std::invalid_argument("Invalid course prism ID");
            const auto& p = course.prisms[id - 1];
            test(result, p, course.thickness, center, movement, p.normal, radius, 1);
        }
    }
    // Each object searches the cell of its own grid that contains the center.
    // Object faces follow the course faces, so equal depths keep the course contact.
    for (const auto& mesh : meshes) {
        const auto list = search(mesh.tree, mesh.local(center), mesh);
        if (!list) continue;
        for (auto node = list; auto id = half(mesh.tree, node); node += 2) {
            if (id > mesh.count) throw std::invalid_argument("Invalid object prism ID");
            const auto& p = objectPrisms[mesh.first + id - 1];
            if (p.height > 0) test(result, p, mesh.thickness, center, movement, p.normal, radius, 1);
        }
    }
    // A tilting bridge keeps its faces local: the query moves into the bridge's frame and each
    // contact normal turns back into course space.
    for (const auto& bridge : bridges) {
        const auto apply = [](const std::array<float, 9>& m, Position3 v) {
            return Position3{m[0] * v[0] + m[1] * v[1] + m[2] * v[2], m[3] * v[0] + m[4] * v[1] + m[5] * v[2],
                             m[6] * v[0] + m[7] * v[1] + m[8] * v[2]};
        };
        const auto toLocal = [&](Position3 v) { return apply(bridge.inverse, v); };
        const auto toCourse = [&](Position3 v) { return apply(bridge.rotation, v); };
        const auto& grid = bridge.stages[bridge.stage];
        const auto local = toLocal(center - bridge.position);
        const auto list = search(grid.tree, local, grid);
        if (!list) continue;
        const auto motion = stationary ? Position3{} : toLocal(movement);
        for (auto node = list; auto id = half(grid.tree, node); node += 2) {
            if (id > grid.prisms.size()) throw std::invalid_argument("Invalid bridge prism ID");
            const auto& p = grid.prisms[id - 1];
            test(result, p, grid.thickness, local, motion, toCourse(p.normal), radius, 1);
        }
    }
    // A rock or crane tests both positions in file space through its current transform, with the
    // radius and depths in file units (807C53A4 and 807C3E84).
    for (const auto& [grid, platform, rotation, position] : movingMeshes) {
        const float scale = platform.scale()[1], inverse = 1 / scale;
        const auto at = rotation.unrotate(center - position) * inverse;
        const auto list = search(grid.tree, at, grid);
        if (!list) continue;
        const auto moved = stationary ? Position3{} : at - rotation.unrotate(previous - position) * inverse;
        for (auto node = list; auto id = half(grid.tree, node); node += 2) {
            if (id > grid.prisms.size()) throw std::invalid_argument("Invalid object prism ID");
            const auto& p = grid.prisms[id - 1];
            test(result, p, grid.thickness, at, moved, rotation.rotate(p.normal), radius * inverse, scale);
        }
    }
    const auto record = [&](std::uint16_t attribute, float depth, Position3 normal, Position3 push) {
        result.add(attribute, depth, normal, push);
    };
    for (const auto& road : twistedWays) twistedContacts(road, objectClock, center, radius, mask, record);
    // ObjColManager::checkSphereFull (0x807C58D4, 0x807C3CF0): the query enters the mushroom's frame,
    // shrinks by its scale with the radius, and depths grow back by it.
    for (const auto& mushroom : kinoko) {
        const float scale = mushroom.motion.collisionScale(), shrink = 1 / scale;
        const auto& grid = mushroom.grid;
        const auto local = mushroom.frame.toLocal(center) * shrink;
        const auto list = search(grid.tree, local, grid);
        if (!list) continue;
        const auto motion = stationary ? Position3{} : local - mushroom.frame.toLocal(previous) * shrink;
        GroundContact part;
        Accumulator gathered(part, soft);
        for (auto node = list; auto id = half(grid.tree, node); node += 2) {
            if (id > grid.prisms.size()) throw std::invalid_argument("Invalid object prism ID");
            const auto& p = grid.prisms[id - 1];
            test(gathered, p, grid.thickness, local, motion, p.normal, radius * shrink, scale);
        }
        result.merge(gathered, mushroom.frame);
    }
    // Surfaces without a collision file follow every file, so an equal depth keeps the earlier floor.
    for (const auto& object : analytic) {
        const auto found = AnalyticFloors::contact(object, center, radius, mask, objectClock.raceTimer);
        if (found.type) result.add(found.attribute, found.depth, found.normal, found.push);
    }
    result.finish(belts, center, objectClock.raceTimer);
    return hit;
}

Position3 CoursePhysics::spawnPosition(Position3 grid, float clearance) const {
    constexpr float radius = 100.f;
    constexpr float absent = std::numeric_limits<float>::infinity();
    const auto hit = sphere(grid, {absent, absent, absent}, radius, ~0u);
    if (!(hit.types & floorMask)) return grid;
    const auto ground = grid + hit.displacement - hit.floorNormal * radius;
    return ground + hit.floorNormal * clearance;
}

}  // namespace native::course
