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
constexpr float degree = std::numbers::pi_v<float> / 180;  // 0x3C8EFA35, as Obj_construct uses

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

std::string objectCollisionFile(std::uint16_t objectId) {
    switch (objectId) {
        case 319: return "wldokangc.kcl";
        case 535: return "mdush.kcl";
        case 537: return "democol.kcl";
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
    // A query enters the object through 1 / scale, so a placement without a positive finite Y
    // scale has no reachable faces.
    for (const auto& object : objects.fixed) {
        const float scale = object.scale[1];
        if (!(scale > 0 && std::isfinite(scale))) continue;
        if (auto grid = objectGrid(object.kcl))
            fixed.push_back({{std::move(*grid), ObjectFrame::make(object.rotationDegrees * degree, object.position), scale},
                             object.row});
    }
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
        placed.row = bridge.row;
        bridges.push_back(std::move(placed));
    }
    poses.resize(bridges.size());
    for (const auto& placed : objects.platforms) {
        const auto& [platform, file, row] = placed;
        if (platform.kind() == Platform::Kind::twistedWay)
            twistedWays.push_back(placed);
        else if (platform.kind() == Platform::Kind::volcanoRock) {
            if (auto grid = objectGrid(file))
                rocks.push_back({platform, {std::move(*grid), {}, platform.scale()[1]}, row});
        } else if (auto grid = objectGrid(file))
            movingMeshes.push_back({std::move(*grid), platform, RouteRotation(platform.rotationDegrees()), {}, {}, row});
    }
    for (const auto& mushroom : objects.kinoko) {
        auto grid = objectGrid(mushroom.kcl);
        if (!grid) continue;
        const KinokoMotion motion(mushroom);
        kinoko.push_back({mushroom,
                          {std::move(*grid), ObjectFrame::make(motion.radians(), motion.position()),
                           motion.collisionScale()},
                          motion});
    }
    for (const auto& [object, file, row] : objects.moving)
        if (auto grid = objectGrid(file)) movers.push_back({object, {std::move(*grid), {}, 1}, row});
    for (const auto& [piece, files, row] : objects.pieces) {
        const auto still = piece.placement();
        Piece placed{piece, {}, row, PieceRotation(still.radians)};
        for (unsigned i = 0; i < files.size(); ++i)
            if (auto grid = objectGrid(files[i]))
                placed.meshes[i] = LocalMesh{std::move(*grid), ObjectFrame::make(still.radians, still.position), still.scale};
        pieces.push_back(std::move(placed));
    }
    sea = objects.sea;
    advance({});
}

void CoursePhysics::advance(const ObjectClock& clock) {
    objectClock = clock;
    if (sea) seaHeight = sea->level(clock);
    tiltBridges(clock.raceTimer);
    for (auto& mesh : movingMeshes) {
        mesh.position = mesh.platform.position(clock);
        mesh.movement = mesh.platform.movement(clock);
    }
    // A rock's collision frame follows it like a mushroom's: makeRT of its rotation and position.
    for (auto& [platform, mesh, row] : rocks) {
        const auto rotation = platform.rotationDegrees();
        const Position3 radians{rotation[0] * degree, rotation[1] * degree, rotation[2] * degree};
        mesh.frame = ObjectFrame::make(radians, platform.position(clock));
        mesh.movement = platform.movement(clock);
    }
    updateKinoko(clock.updates);
    for (auto& [object, mesh, row] : movers) {
        const auto pose = object.pose(clock);
        mesh.frame = ObjectFrame::make(pose.radians, pose.position);
        mesh.scale = pose.scale;
        mesh.removed = pose.removed;
        mesh.movement = object.movement(clock);
    }
    // 0x80818334: the intact and "b" files follow the piece and share its movement, the "c" file
    // keeps its placement and none.
    for (auto& [piece, meshes, row, rotation] : pieces) {
        const auto pose = piece.collisionPose(clock.raceTimer);
        const auto frame = ObjectFrame::make(rotation.after(piece.collisionRounds(clock)), pose.position);
        for (unsigned i = 0; i < 2; ++i)
            if (meshes[i]) meshes[i]->frame = frame, meshes[i]->movement = piece.movement(clock.raceTimer);
    }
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
        mushroom.mesh.frame = ObjectFrame::make(mushroom.motion.radians(), mushroom.motion.position());
    }
    kinokoUpdates = updates;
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
        keep(hit.fallBoundary, type == 1u << 16, depth, attribute);
        keep(hit.bodyWall, type & bodyWallMask, depth, attribute);
        keep(belt, type == 1u << 21, depth, attribute);
        keep(audience, type == audienceMask, depth, attribute);
        keep(cannon, type == cannonMask, depth, attribute);
        keep(water, type == waterMask, depth, attribute);
        if (!(type & (floorMask | wallMask))) return;
        widen(hit.low, hit.high, push, push);
        if (type & floorMask) objectFloor = std::max(objectFloor, depth);
        if ((type & floorMask) && depth > hit.floorDepth) {
            hit.floorDepth = depth;
            hit.floorNormal = normal;
            hit.floorAttribute = attribute;
            hit.support.reset();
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
    // frame, the deepest of each kind is kept, and a floor deeper than +0x50 brings the object's
    // movement vector along. A moving drivable object passes its support number.
    void merge(const Accumulator& local, const ObjectFrame& frame, Position3 objectMovement,
               std::optional<std::size_t> support) {
        const auto& part = local.hit;
        if (part.types & floorMask) move(part.floorDepth, objectMovement);
        if (part.softWall) {
            auto& soft = hit.softWall;
            widen(soft.low, soft.high, frame.rotate(part.softWall.low), frame.rotate(part.softWall.high));
            if (part.softWall.depth > soft.depth) soft.depth = part.softWall.depth, soft.normal = frame.rotate(part.softWall.normal);
        }
        if (!part) return;
        hit.types |= part.types;
        for (auto [mine, theirs] : {std::pair{&hit.ramp, &part.ramp}, {&hit.jumpPad, &part.jumpPad},
                                    {&hit.halfPipe, &part.halfPipe}, {&hit.fallBoundary, &part.fallBoundary},
                                    {&hit.bodyWall, &part.bodyWall}, {&belt, &local.belt},
                                    {&audience, &local.audience}, {&cannon, &local.cannon},
                                    {&water, &local.water}})
            keep(*mine, true, theirs->depth, theirs->attribute);
        if (!(part.types & (floorMask | wallMask))) return;
        widen(hit.low, hit.high, frame.rotate(part.low), frame.rotate(part.high));
        if (part.floorDepth > hit.floorDepth) {
            hit.floorDepth = part.floorDepth;
            hit.floorNormal = frame.rotate(part.floorNormal);
            hit.floorAttribute = part.floorAttribute;
            hit.support = support;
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
        // Moving water (0x8056E930) takes the deepest type 11 face.
        if (water) hit.waterVariant = int(water.variant());
        if (belt)
            if (const auto velocity = belts.velocity(belt.variant(), center, raceTimer)) move(belt.depth, *velocity);
        if (movement) {
            hit.movement = movement;
            hit.movementDepth = movementDepth;
        }
    }

    // ColInfo +0x3C and +0x50: a source's movement vector replaces the kept one only for a value
    // strictly above the highest so far, which starts at -FLT_MIN.
    void move(float depth, Position3 vector) {
        if (depth > movementDepth) {
            movementDepth = depth;
            movement = vector;
        }
    }
    // An object's own velocity at the depth of the deepest type 21 face so far (0x808011CC).
    void moveWithBelt(Position3 velocity) {
        if (belt) move(belt.depth, velocity);
    }
    // ColInfo::transformInfo for an object whose faces go straight into this result: its own
    // deepest floor between the two calls offers its movement vector.
    void startObject() { objectFloor = 0; }
    void finishObject(Position3 objectMovement) {
        if (objectFloor > 0) move(objectFloor, objectMovement);
    }

private:
    static constexpr std::uint16_t softWallBit = 0x8000;
    GroundContact& hit;
    bool setApart;
    ClosestFace belt, audience, cannon, water;
    std::optional<Position3> movement;
    float movementDepth{-std::numeric_limits<float>::min()};
    float objectFloor{};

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
                                    SoftWalls soft, unsigned racer) const {
    GroundContact hit;
    // Every object kind below skips a conditional object this query does not see.
    const auto present = [&](std::uint16_t row) { return objectPresence.collides(row, racer); };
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
    // ObjColManager::checkSphereFull (0x807C58D4, 0x807C3CF0): the query enters the object's frame,
    // shrinks by its scale with the radius, and depths grow back by it. Returns whether it touched.
    const auto local = [&](const LocalMesh& mesh, std::optional<std::size_t> support = std::nullopt) {
        const float scale = mesh.scale, shrink = 1 / scale;
        const auto& grid = mesh.grid;
        const auto at = mesh.frame.toLocal(center) * shrink;
        const auto list = search(grid.tree, at, grid);
        if (!list) return false;
        const auto motion = stationary ? Position3{} : at - mesh.frame.toLocal(previous) * shrink;
        GroundContact part;
        Accumulator gathered(part, soft);
        for (auto node = list; auto id = half(grid.tree, node); node += 2) {
            if (id > grid.prisms.size()) throw std::invalid_argument("Invalid object prism ID");
            const auto& p = grid.prisms[id - 1];
            test(gathered, p, grid.thickness, at, motion, p.normal, radius * shrink, scale);
        }
        result.merge(gathered, mesh.frame, mesh.movement, support);
        return bool(part);
    };
    // Fixed objects follow the course faces, so equal depths keep the course contact.
    for (const auto& [mesh, row] : fixed)
        if (present(row)) local(mesh);
    // A tilting bridge keeps its faces local: the query moves into the bridge's frame and each
    // contact normal turns back into course space. Its update hands its collision no movement.
    for (const auto& bridge : bridges) {
        if (!present(bridge.row)) continue;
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
        result.startObject();
        for (auto node = list; auto id = half(grid.tree, node); node += 2) {
            if (id > grid.prisms.size()) throw std::invalid_argument("Invalid bridge prism ID");
            const auto& p = grid.prisms[id - 1];
            test(result, p, grid.thickness, local, motion, toCourse(p.normal), radius, 1);
        }
        result.finishObject({});
    }
    // A crane tests both positions in file space through its current transform, with the radius
    // and depths in file units (807C53A4 and 807C3E84).
    for (const auto& [grid, platform, rotation, position, crane, row] : movingMeshes) {
        if (!present(row)) continue;
        const float scale = platform.scale()[1], inverse = 1 / scale;
        const auto at = rotation.unrotate(center - position) * inverse;
        const auto list = search(grid.tree, at, grid);
        if (!list) continue;
        const auto moved = stationary ? Position3{} : at - rotation.unrotate(previous - position) * inverse;
        result.startObject();
        for (auto node = list; auto id = half(grid.tree, node); node += 2) {
            if (id > grid.prisms.size()) throw std::invalid_argument("Invalid object prism ID");
            const auto& p = grid.prisms[id - 1];
            test(result, p, grid.thickness, at, moved, rotation.rotate(p.normal), radius * inverse, scale);
        }
        result.finishObject(crane);
    }
    const auto record = [&](std::uint16_t attribute, float depth, Position3 normal, Position3 push) {
        result.add(attribute, depth, normal, push);
    };
    for (const auto& road : twistedWays)
        if (present(road.row)) twistedContacts(road.platform, objectClock, center, radius, mask, record);
    // Supports are numbered as supportMesh documents.
    std::size_t nextSupport = 0;
    for (const auto& mushroom : kinoko) {
        const auto index = nextSupport++;
        if (present(mushroom.placement.row)) local(mushroom.mesh, index);
    }
    for (const auto& rock : rocks) {
        const auto index = nextSupport++;
        if (present(rock.row)) local(rock.mesh, index);
    }
    // A falling piece tests its intact file alone until it shakes, and its "c" file alone once it
    // has fallen. In between, a miss on one file tries the next (0x808199A8). The "c" file stays
    // at the placement, so it supports nothing.
    for (const auto& [piece, meshes, row, rotation] : pieces) {
        const auto index = nextSupport++;
        if (!present(row)) continue;
        const auto touch = [&](unsigned i) {
            return meshes[i] && local(*meshes[i], i < 2 ? std::optional{index} : std::nullopt);
        };
        switch (piece.phase(objectClock.raceTimer)) {
            case FallingPiece::Phase::intact: touch(0); break;
            case FallingPiece::Phase::fallen: touch(2); break;
            default: touch(0) || touch(1) || touch(2); break;
        }
    }
    // An escalator tests only queries inside its height gate. Once it touched one, it serves the
    // deepest type 21 face found so far (0x808011CC). The roulette offers its own vector at a fixed
    // 100 to any push query that touched it (0x8086B33C, 0x8086B878, 0x808B20A0). A plain query
    // keeps only its collision's zero, which the one plain probe here never reads. Its offer to
    // queries outside its box that already hold a ramp, jump pad or type 6 variant 1 face is not
    // ported; no recording reaches it.
    constexpr float roulettePriority = 100;
    for (const auto& [object, mesh, row] : movers) {
        const auto index = nextSupport++;
        if (!present(row) || mesh.removed || !object.reaches(center) || !local(mesh, index)) continue;
        if (const auto velocity = object.surfaceVelocity(objectClock.raceTimer)) result.moveWithBelt(*velocity);
        if (object.kind() == MovingObject::Kind::roulette) result.move(roulettePriority, object.turnMovement(center));
    }
    // Surfaces without a collision file follow every file, so an equal depth keeps the earlier floor.
    for (const auto& object : analytic) {
        if (!present(object.row)) continue;
        const auto found = AnalyticFloors::contact(object, center, radius, mask, objectClock.raceTimer);
        if (!found.type) continue;
        result.add(found.attribute, found.depth, found.normal, found.push);
        // The wave road records its boost ramp as a second entry, type 7 with no variant.
        if (found.type & 1u << 7) result.add(7, found.depth, found.normal, found.push);
        if (found.movement) result.move(found.depth, *found.movement);
    }
    result.finish(belts, center, objectClock.raceTimer);
    return hit;
}

const CoursePhysics::LocalMesh* CoursePhysics::supportMesh(std::size_t index) const {
    if (index < kinoko.size()) return &kinoko[index].mesh;
    index -= kinoko.size();
    if (index < rocks.size()) return &rocks[index].mesh;
    index -= rocks.size();
    if (index < pieces.size()) {
        const auto& meshes = pieces[index].meshes;
        return meshes[0] ? &*meshes[0] : meshes[1] ? &*meshes[1] : nullptr;
    }
    index -= pieces.size();
    return index < movers.size() ? &movers[index].mesh : nullptr;
}

CoursePhysics::SupportFrame CoursePhysics::supportFrame(std::size_t index) const {
    const auto* mesh = supportMesh(index);
    if (!mesh) return {};
    return {mesh->frame, mesh->scale};
}

Position3 CoursePhysics::SupportFrame::toLocal(Position3 p) const { return frame.toLocal(p) * (1 / scale); }

// PSMTXMultVec of the frame, after the collision scale.
Position3 CoursePhysics::SupportFrame::toCourse(Position3 p) const {
    const auto v = p * scale;
    Position3 out;
    for (int r = 0; r < 3; ++r) {
        const float* m = &frame.matrix[r * 4];
        out[r] = std::fma(m[2], v[2], m[0] * v[0]) + (m[3] + m[1] * v[1]);
    }
    return out;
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
