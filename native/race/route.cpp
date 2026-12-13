#include "route.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>
#include <stdexcept>
#include <string>
#include <string_view>

namespace native::race {
namespace {

using std::uint16_t;
using std::uint32_t;
using std::uint8_t;
using View = std::span<const uint8_t>;

[[noreturn]] void invalid(std::string_view reason) {
    throw std::runtime_error("Invalid course.kmp: " + std::string(reason));
}

// Keep each section's cursor bounded by the next section, even for variable-length POTI paths.
struct Reader {
    View bytes;
    View take(std::size_t n) {
        if (bytes.size() < n) invalid("truncated record");
        const View result = bytes.first(n);
        bytes = bytes.subspan(n);
        return result;
    }
    std::string_view tag() { return {reinterpret_cast<const char*>(take(4).data()), 4}; }
    uint8_t byte() { return take(1)[0]; }
    uint16_t half() {
        const auto b = take(2);
        return static_cast<uint16_t>((b[0] << 8) | b[1]);
    }
    std::int16_t signedHalf() { return std::bit_cast<std::int16_t>(half()); }
    uint32_t word() {
        const auto hi = half();
        return (uint32_t{hi} << 16) | half();
    }
    float number() {
        const float f = std::bit_cast<float>(word());
        if (!std::isfinite(f)) invalid("non-finite coordinate");
        return f;
    }
    Vec3 vec() { return {number(), number(), number()}; }
};

constexpr uint16_t checkpointMusicMark = 0x5252;

void section(CourseRoute& route, Reader in, uint32_t version) {
    const auto tag = in.tag();
    if (tag == "KTPT" && version < 1831) {
        // Early course files have one uncounted start point.
        route.starts.push_back({in.vec(), in.vec(), -1});
        return;
    }
    const auto count = in.half();
    const auto extra = in.half();
    if (tag == "CAME" && version >= 1920) {
        route.openingCamera = static_cast<uint8_t>(extra >> 8);
        route.selectionCamera = static_cast<uint8_t>(extra);
    }
    std::size_t totalPoints = 0;
    for (unsigned i = 0; i < count; ++i) {
        if (tag == "KTPT") {
            route.starts.push_back({in.vec(), in.vec(), in.signedHalf()});
            in.take(2);
        } else if (tag == "ENPT" || tag == "ITPT") {
            auto& points = tag == "ENPT" ? route.enemyPoints : route.itemPoints;
            if (version < 1831)
                points.push_back({in.vec(), 0, 0, 0, 0});
            else
                points.push_back({in.vec(), in.number(), in.half(), in.byte(), in.byte()});
        } else if (tag == "ENPH" || tag == "ITPH" || tag == "CKPH") {
            auto& groups = tag == "ENPH"   ? route.enemyGroups
                           : tag == "ITPH" ? route.itemGroups
                                           : route.checkpointGroups;
            auto& group = groups.emplace_back();
            group.start = in.byte();
            group.count = in.byte();
            for (auto& link : group.previous) link = in.byte();
            for (auto& link : group.next) link = in.byte();
            group.setting = in.half();
        } else if (tag == "CKPT") {
            route.checkpoints.push_back(
                {{in.number(), in.number()}, {in.number(), in.number()}, in.byte(), in.byte(), in.byte(), in.byte()});
        } else if (tag == "GOBJ") {
            auto& object = route.objects.emplace_back();
            object.id = in.half();
            object.reference = in.half();
            object.position = in.vec();
            object.rotation = in.vec();
            object.scale = in.vec();
            object.route = in.half();
            for (auto& setting : object.settings) setting = in.half();
            object.presence = in.half();
        } else if (tag == "POTI") {
            auto& path = route.objectRoutes.emplace_back();
            const unsigned points = in.half();
            path.smooth = in.byte() != 0;
            path.cyclic = in.byte() == 0;
            totalPoints += points;
            if (points > in.bytes.size() / 16) invalid("short object route");
            path.points.reserve(points);
            for (unsigned p = 0; p < points; ++p) path.points.push_back({in.vec(), in.half(), in.half()});
        } else if (tag == "AREA") {
            auto& area = route.areas.emplace_back(CourseArea{in.byte(), in.byte(), in.byte(), in.byte(), in.vec(),
                                                             in.vec(), in.vec(), in.half(), in.half(), 255, 255});
            if (version >= 2200) {
                area.route = in.byte();
                area.enemyPoint = in.byte();
                in.take(2);
            }
        } else if (tag == "CAME") {
            route.cameras.push_back({in.byte(), in.byte(), in.byte(), in.byte(), in.half(), in.half(), in.half(),
                                     in.byte(), in.byte(), in.vec(), in.vec(), in.number(), in.number(), in.vec(),
                                     in.vec(), version >= 1831 ? in.number() : 0.0f});
        } else if (tag == "JGPT") {
            route.respawns.push_back({in.vec(), in.vec(), in.half(), in.signedHalf()});
        } else if (tag == "CNPT" || tag == "MSPT") {
            auto& points = tag == "CNPT" ? route.cannons : route.missions;
            points.push_back({in.vec(), in.vec(), in.half(), in.signedHalf()});
        } else if (tag == "STGI") {
            auto& stage = route.stage;
            stage = {in.byte(), in.byte(), in.byte(), in.byte(), in.word()};
            if (version >= 2321) {
                stage.flareAlpha = in.byte();
                in.take(1);
                // Retro tracks may encode a speed multiplier as the top half of a float.
                const uint32_t bits = uint32_t{in.half()} << 16;
                if (bits) {
                    const float factor = std::bit_cast<float>(bits);
                    if (!std::isfinite(factor) || factor <= 0.0f) invalid("invalid speed factor");
                    stage.speedFactor = factor;
                }
            }
        } else {
            return;  // Preserve compatibility with optional track extensions.
        }
    }
    if (tag == "POTI" && totalPoints != extra) invalid("object route point count mismatch");
    // The flag bytes follow the gate records. A section too short to hold them has none.
    if (tag == "CKPT" && extra == checkpointMusicMark && in.bytes.size() >= count) {
        const auto flags = in.take(count);
        route.checkpointMusic.assign(flags.begin(), flags.end());
    }
}

void checkGroups(const std::vector<RouteGroup>& groups, std::size_t points) {
    for (const auto& group : groups) {
        if (!group.count || group.start + std::size_t{group.count} > points) invalid("group outside point list");
        for (const auto& links : {group.previous, group.next})
            for (auto id : links)
                if (id != 255 && id >= groups.size()) invalid("group link outside group list");
    }
}

constexpr float radians = std::numbers::pi_v<float> / 180.f;

// The same local axes govern grid placement, respawns and the search for an initial path point.
struct Axes {
    Vec3 right, up, forward;
    explicit Axes(Vec3 rotation) {
        const Vec3 a = rotation * radians;
        const float sx = std::sin(a.x), sy = std::sin(a.y), sz = std::sin(a.z);
        const float cx = std::cos(a.x), cy = std::cos(a.y), cz = std::cos(a.z);
        right = {cz * cy, sz * cy, -sy};
        up = {cz * sy * sx - sz * cx, sz * sy * sx + cz * cx, cy * sx};
        forward = {cz * sy * cx + sz * sx, sz * sy * cx - cz * sx, cy * cx};
    }
};

uint8_t firstPoint(const std::vector<RoutePoint>& points, Vec3 position, const Axes& axes, float slope) {
    float nearest = 0;
    uint8_t best = 255;
    for (std::size_t i = 0; i < points.size() && i < 255; ++i) {
        const Vec3 offset = points[i].position - position;
        const float depth = dot(axes.forward, offset);
        if (depth < 0 || (best != 255 && depth >= nearest)) continue;
        const float x = dot(axes.right, offset), y = dot(axes.up, offset);
        const float radius = depth * slope;
        if (x * x + y * y < radius * radius) {
            nearest = depth;
            best = static_cast<uint8_t>(i);
        }
    }
    return best == 255 ? 0 : best;
}

}  // namespace

CourseRoute readRoute(std::span<const std::uint8_t> data) {
    Reader header{data};
    if (header.tag() != "RKMD") invalid("expected RKMD header");
    const std::size_t size = header.word(), count = header.half(), base = header.half();
    if (!count || base < 12 + count * 4 || base > size || size > data.size()) invalid("bad header size");
    // The table is at the end of the header. The oldest supplied tracks omit the version word.
    const std::size_t table = base - count * 4;
    Reader offsets{data.subspan(table, count * 4)};
    const uint32_t version = table >= 16 ? Reader{data.subspan(table - 4)}.word() : 0;
    std::vector<std::size_t> positions;
    for (std::size_t i = 0; i < count; ++i) {
        const auto offset = offsets.word();
        if (offset >= size - base) invalid("section outside file");
        positions.push_back(base + offset);
    }
    std::sort(positions.begin(), positions.end());
    positions.push_back(size);
    CourseRoute route;
    for (std::size_t i = 0; i < count; ++i)
        section(route, Reader{data.subspan(positions[i], positions[i + 1] - positions[i])}, version);

    checkGroups(route.enemyGroups, route.enemyPoints.size());
    checkGroups(route.itemGroups, route.itemPoints.size());
    checkGroups(route.checkpointGroups, route.checkpoints.size());
    for (const auto& gate : route.checkpoints)
        for (auto id : {gate.previous, gate.next})
            if (id != 255 && id >= route.checkpoints.size()) invalid("invalid checkpoint link");

    // Slopes from the course's interpolated angle table at 20 and 15 degrees.
    constexpr float startSlope = 0.36397010f, respawnSlope = 0.26794952f;
    for (auto& point : route.starts)
        point.enemyPoint = firstPoint(route.enemyPoints, point.position, Axes(point.rotation), startSlope);
    for (auto& point : route.respawns) {
        const Axes axes(point.rotation);
        point.enemyPoint = firstPoint(route.enemyPoints, point.position, axes, respawnSlope);
        point.itemPoint = firstPoint(route.itemPoints, point.position, axes, respawnSlope);
    }
    return route;
}

StartPoint gridStart(const CourseRoute& route, unsigned slot, unsigned count) {
    if (count > 12 || slot >= count) throw std::out_of_range("Invalid starting grid slot");
    if (route.starts.empty()) throw std::runtime_error("No starting point in course.kmp");
    if (route.starts.front().player != -1) {
        for (const auto& point : route.starts)
            if (point.player == static_cast<int>(slot)) return point;
    }
    StartPoint result = route.starts.front();
    if (count == 1) return result;
    // Lane offsets in tenths of the grid half-width. A new row begins when the lane resets.
    static constexpr int lane[12][12] = {{0},
                                         {-5, 5},
                                         {-10, 0, 10},
                                         {-10, 5, -5, 10},
                                         {-10, 0, 10, -5, 5},
                                         {-10, -2, 6, -6, 2, 10},
                                         {-5, 5, -10, 0, 10, -5, 5},
                                         {-10, 0, 10, -5, 5, -10, 0, 10},
                                         {-10, -2, 6, -6, 2, 10, -10, -2, 6},
                                         {-10, 0, 10, -5, 5, -10, 0, 10, -5, 5},
                                         {-10, -2, 6, -6, 2, 10, -10, -2, 6, -6, 2},
                                         {-10, -2, 6, -6, 2, 10, -10, -2, 6, -6, 2, 10}};
    const auto& lanes = lane[count - 1];
    unsigned row = 0;
    for (unsigned i = 1; i <= slot; ++i) row += lanes[i] < lanes[i - 1];
    const bool compact = route.stage.spacing == 1;
    const float slope = compact ? 0.46630749f : 0.57734984f;  // 25 or 30 degrees
    const float across = 80.f * lanes[slot] * (route.stage.pole == 1 ? -1.f : 1.f);
    const float stagger = 80.f * (lanes[slot] - lanes[0]) * slope;
    const float behind =
        1200.f * row + (compact ? 250.f : 400.f) * (row / 2) + (compact ? 0.f : 100.f) * ((row + 1) / 2) + stagger;
    const Axes axes(result.rotation);
    result.position -= axes.right * across + axes.forward * behind;
    return result;
}

bool CourseArea::contains(Vec3 point) const {
    const Vec3 delta = point - position;
    const Vec3 extents = scale * 5000.f;
    const float height = shape == 0 ? 2.f * extents.y : extents.y;
    const float radiusSquared = extents.x * extents.x + extents.z * extents.z + (shape == 0 ? height * height : 0.f);
    if (dot(delta, delta) > radiusSquared) return false;
    const Axes axes(rotation);
    const float y = dot(axes.up, delta);
    if (y > height) return false;
    const float x = dot(axes.right, delta), z = dot(axes.forward, delta);
    if (shape == 0) return y >= 0 && std::abs(x) <= extents.x && std::abs(z) <= extents.z;
    if (shape != 1 || scale.z == 0) return false;
    // Cylinders use the bounding sphere for the lower limit, with a flat upper cap.
    const float scaledZ = z * (scale.x / scale.z);
    return x * x + scaledZ * scaledZ <= extents.x * extents.x;
}

int CourseRoute::areaAt(Vec3 position, uint8_t type, int active) const {
    return race::areaAt(areas, position, type, active);
}

int areaAt(std::span<const CourseArea> areas, Vec3 position, uint8_t type, int active) {
    if (active >= 0 && static_cast<std::size_t>(active) < areas.size() && areas[active].type == type &&
        areas[active].contains(position))
        return active;
    int best = -1;
    for (std::size_t i = 0; i < areas.size(); ++i) {
        if (areas[i].type != type || (best >= 0 && areas[best].priority >= areas[i].priority)) continue;
        if (areas[i].contains(position)) best = static_cast<int>(i);
    }
    return best;
}

bool fallAreaApplies(const CourseArea& area, uint16_t checkpoint, uint8_t key) {
    const unsigned first = area.setting1, end = area.setting2;
    if (area.route == 1) return (first == 0 && key == end) || (first == 1 && key != end);
    if (area.route != 255 || (!first && !end)) return true;
    if (first <= end) return first <= checkpoint && checkpoint < end;
    return checkpoint >= first || checkpoint < end;
}

}  // namespace native::race
