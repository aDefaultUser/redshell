// Checks of when a kart starts falling and when it reaches its marker, on a synthetic vehicle and
// collision file. The loop calls the driver in RaceScene's order: the fall countdown, the
// relocation it asks for, then the update. Retro Rewind's brake drift and fast fall gates run on
// the same vehicle. Given the extracted disc's files directory, it also
// checks the hard cap on the soft speed limit with a real kart and a bike's lift after an air drift.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "archive.hpp"
#include "cannon.hpp"
#include "course_physics.hpp"
#include "driver.hpp"
#include "route.hpp"
#include "suspension.hpp"

namespace {
using namespace native;
using course::Driver;
using course::Position3;
using Bytes = std::vector<std::uint8_t>;

int failures = 0;
void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        std::cerr << "FAIL " << what << "\n";
    }
}

struct Writer {
    Bytes& b;
    void u32(std::size_t at, std::uint32_t v) {
        for (unsigned i = 0; i < 4; ++i) b[at + i] = std::uint8_t(v >> (24 - 8 * i));
    }
    void u16(std::size_t at, std::uint16_t v) { b[at] = std::uint8_t(v >> 8), b[at + 1] = std::uint8_t(v); }
    void f32(std::size_t at, float v) { u32(at, std::bit_cast<std::uint32_t>(v)); }
    void vec(std::size_t at, Position3 v) {
        for (unsigned i = 0; i < 3; ++i) f32(at + 4 * i, v[i]);
    }
};

// One upward triangle (0,y,0), (4000,y,0), (0,y,4000) with the given attribute in a single 8192
// cell from -1000, as in check_extensions.
Bytes triangleKcl(float y, std::uint16_t attribute) {
    Bytes b(0x200);
    Writer w{b};
    const std::size_t vertices = 0x40, normals = 0x4c, prisms = 0x7c, tree = 0x8c;
    w.u32(0, vertices), w.u32(4, normals), w.u32(8, prisms - 0x10), w.u32(12, tree);
    w.f32(16, 300);
    for (unsigned i = 0; i < 3; ++i) w.f32(20 + 4 * i, -1000), w.u32(32 + 4 * i, 0xffffe000u);
    w.u32(44, 13), w.u32(48, 0), w.u32(52, 0);
    w.vec(vertices, {0, y, 0});
    const float s = 0.70710678f;
    const Position3 n[4] = {{0, 1, 0}, {0, 0, -1}, {-1, 0, 0}, {s, 0, s}};
    for (unsigned k = 0; k < 4; ++k) w.vec(normals + 12 * k, n[k]);
    w.f32(prisms, 4000 * s);
    w.u16(prisms + 4, 0), w.u16(prisms + 6, 0), w.u16(prisms + 8, 1), w.u16(prisms + 10, 2), w.u16(prisms + 12, 3);
    w.u16(prisms + 14, attribute);
    w.u32(tree, 0x80000004u);
    w.u16(tree + 6, 1), w.u16(tree + 8, 0);
    b.resize(tree + 16);
    return b;
}

// A four-wheel kart: one body sphere and two axles.
Bytes vehicleBsp() {
    Bytes b(0x25c);
    Writer w{b};
    w.f32(0, 20);
    w.u16(4, 1), w.vec(8, {0, 50, 0}), w.f32(20, 50);
    w.vec(0x184, {100, 60, 150});
    w.f32(0x19c, 1);
    for (unsigned axle = 0; axle < 2; ++axle) {
        const std::size_t at = 0x1a4 + axle * 0x2c;
        w.u16(at, 1);
        w.f32(at + 4, 1000), w.f32(at + 8, 100), w.f32(at + 12, 40);
        w.vec(at + 16, {60, 0, axle ? -80.f : 80.f});
        w.f32(at + 32, 15), w.f32(at + 36, 15);
    }
    return b;
}

// One-row parameter tables: the kart sets mass, top speed and lift, the driver adds nothing.
Bytes parameterTable(bool kart) {
    Bytes b(4 + 396);
    Writer w{b};
    w.u32(0, 1);
    if (kart) w.f32(4 + 0x10, 1), w.f32(4 + 0x18, 80), w.f32(4 + 0x180, 1);
    return b;
}

struct Race {
    Bytes kcl, bsp = vehicleBsp(), karts = parameterTable(true), drivers = parameterTable(false);
    course::CoursePhysics physics;
    course::KartGeometry geometry{bsp};
    course::DriverStats stats{karts, drivers, 0, 0, {}};
    Driver driver;
    unsigned tick{};

    Race(Bytes collision, Position3 start, const course::CourseObjects& objects = {})
        : kcl(std::move(collision)), physics(kcl, objects), driver(physics, geometry, stats, start, {0, 0, 0}) {}

    // One racing update. True if it relocated the kart to marker.
    bool step(Position3 marker) {
        const bool due = driver.fallExpired();
        if (due) driver.relocate(marker, 0);
        driver.advance({.racing = true});
        ++tick;
        return due;
    }
    float y() const { return driver.state().position[1]; }
};

// Nothing below the kart: it falls past y = 0 and is moved 130 updates after the first update
// that ended below zero. The fall shows from the update after that one.
void belowZero() {
    const Position3 open{-20000, 300, -20000}, marker{-20000, 3000, -20000};
    Race race(triangleKcl(0, 0), open);
    std::optional<unsigned> below, started, moved;
    while (race.tick < 400 && !moved) {
        const unsigned tick = race.tick;
        const auto before = race.driver.rescue();
        if (race.step(marker)) moved = tick;
        if (!std::isfinite(race.y())) break;
        if (!started && before == Driver::Rescue::none && race.driver.rescue() != Driver::Rescue::none) started = tick;
        if (!below && race.y() < 0) below = tick;
    }
    check(below && started && moved, "a free fall goes below zero and is relocated");
    if (!below || !started || !moved) return;
    check(*started == *below + 1, "the fall starts on the update after the first one below zero");
    check(*moved == *below + 130, "relocated 130 updates after the first update below zero");
    check(race.driver.rescue() == Driver::Rescue::lowering && race.y() > 0, "lowering from the marker");
    // A forced rescue while lowering neither restarts the fall nor moves the kart again.
    race.driver.startFall();
    check(race.driver.rescue() == Driver::Rescue::lowering, "no fall starts while lowering");
    check(!race.driver.state().routeTrigger, "a relocation clears the route trigger");

    // The lowering kart is held above zero, then falls again on its own count.
    std::optional<unsigned> again, second;
    while (race.tick < *moved + 600 && !second) {
        const unsigned tick = race.tick;
        if (race.step(marker)) second = tick;
        if (!again && race.y() < 0) again = tick;
    }
    check(again && second && *second == *again + 130, "a second fall below zero counts from its own first update");
}

// A type 16 face at y = 1000 starts the fall from the update itself. Passing below zero later
// neither restarts nor extends it.
void boundaryFirst() {
    const Position3 marker{-20000, 3000, -20000};
    Race race(triangleKcl(1000, 0x10), {1000, 1200, 1000});
    std::optional<unsigned> started, below, moved;
    while (race.tick < 400 && !moved) {
        const unsigned tick = race.tick;
        if (race.step(marker)) moved = tick;
        if (!started && race.driver.rescue() == Driver::Rescue::falling) started = tick;
        if (!below && race.y() < 0) below = tick;
    }
    check(started && below && moved, "a boundary fall passes below zero and is relocated");
    if (!started || !below || !moved) return;
    check(race.y() > 0 || race.driver.rescue() == Driver::Rescue::lowering, "relocated");
    check(*started < *below, "the boundary starts the fall above zero");
    check(*moved == *started + 130, "relocated 130 updates after the boundary, not after going below zero");
}

// A cannon carries the kart below zero without a fall. The fall starts once the flight is over.
void cannon() {
    race::CourseRoute route;
    route.cannons.push_back({{1000, -3000, 30000}, {0, 0, 0}, 0, 0});
    const race::CannonCourse cannons(route, {}, false, 150);
    const Position3 marker{-20000, 3000, -20000};
    Race race(triangleKcl(100, 0x11), {1000, 140, 1000});
    race.driver.useCannons(cannons);
    bool flew = false, fellInFlight = false, belowInFlight = false;
    std::optional<unsigned> moved;
    while (race.tick < 600 && !moved) {
        const unsigned tick = race.tick;
        const float before = race.y();
        if (race.step(marker)) moved = tick;
        if (race.driver.inCannon()) {
            flew = true;
            if (before < 0) belowInFlight = true;
            if (race.driver.rescue() != Driver::Rescue::none) fellInFlight = true;
        }
    }
    check(flew && belowInFlight, "the flight goes below zero");
    check(!fellInFlight, "no fall during the flight");
    check(moved.has_value(), "the kart falls after the flight");
}
// A type 18 face under the kart sets the route trigger from the fall boundary sensor. A
// relocation and a reset clear it.
void routeTrigger() {
    const Position3 marker{-20000, 3000, -20000};
    Race race(triangleKcl(100, 0x12), {1000, 140, 1000});
    bool seen = false;
    for (unsigned i = 0; i < 40 && !seen; ++i) {
        race.step(marker);
        seen = race.driver.state().routeTrigger;
    }
    check(seen, "a type 18 face sets the route trigger");
    race.driver.relocate(marker, 0);
    check(!race.driver.state().routeTrigger, "a relocation clears it");
    race.driver.reset({1000, 140, 1000}, {0, 0, 0});
    check(!race.driver.state().routeTrigger, "a reset clears it");
}

// KartCollide+0x4A: the fourth update in a row whose first sensor sphere touches a solid fall face
// starts the fall. A gap or a relocation starts the count over. A wall in the sphere holds the fall
// back but still counts, so the first update without one falls (as at updates 9061 to 9063 of
// c11r2v0).
void solidFallCount() {
    auto run = [](std::vector<std::pair<bool, bool>> updates, course::SolidFallCount count = {}) {
        std::vector<bool> falls;
        for (auto [solid, wall] : updates) falls.push_back(count.update(solid, wall));
        return falls;
    };
    using Falls = std::vector<bool>;
    const std::pair solid{true, false}, walled{true, true}, open{false, false};
    check(run({solid, solid, solid, solid, solid}) == Falls{false, false, false, true, true},
          "the fourth update in a row falls, not the first");
    check(run({solid, solid, solid, open, solid, solid, solid, solid}) ==
              Falls{false, false, false, false, false, false, false, true},
          "a gap starts the count over");
    check(run({walled, walled, walled, walled, walled, solid}) == Falls{false, false, false, false, false, true},
          "a wall holds the fall back while the count saturates");
    check(run({walled, solid, solid, solid}) == Falls{false, false, false, true}, "an earlier wall still counts");
    course::SolidFallCount count;
    for (int i = 0; i < 3; ++i) count.update(true, false);
    count.clear();
    check(run({solid, solid, solid, solid}, count) == Falls{false, false, false, true},
          "no count is left after a relocation");
}

// A kart at rest on a solid fall face (KCL type 10) falls on its fourth update and moves to its
// marker 130 updates later, without going below zero.
void solidFallFace() {
    const Position3 marker{-20000, 3000, -20000};
    Race race(triangleKcl(100, 0x0a), {1000, 140, 1000});
    std::optional<unsigned> started, moved;
    bool below = false;
    while (race.tick < 300 && !moved) {
        const unsigned tick = race.tick;
        if (race.step(marker)) moved = tick;
        if (!started && race.driver.rescue() == Driver::Rescue::falling) started = tick;
        below = below || (!moved && race.y() < 0);
    }
    check(started == 3u, "the solid fall face starts the fall on the fourth update");
    check(started && moved == *started + 130 && !below, "relocated 130 updates later, above zero");
}

// triangleKcl's solid fall floor (type 10) at y = 100 over the same triangle at wallY as a wall
// (type 12), which counts as a wall whatever its normal.
Bytes floorOverWallKcl(float wallY) {
    Bytes b(0x200);
    Writer w{b};
    const std::size_t vertices = 0x40, normals = 0x58, prisms = 0x88, tree = 0xa8;
    w.u32(0, vertices), w.u32(4, normals), w.u32(8, prisms - 0x10), w.u32(12, tree);
    w.f32(16, 300);
    for (unsigned i = 0; i < 3; ++i) w.f32(20 + 4 * i, -1000), w.u32(32 + 4 * i, 0xffffe000u);
    w.u32(44, 13), w.u32(48, 0), w.u32(52, 0);
    w.vec(vertices, {0, 100, 0});
    w.vec(vertices + 12, {0, wallY, 0});
    const float s = 0.70710678f;
    const Position3 n[4] = {{0, 1, 0}, {0, 0, -1}, {-1, 0, 0}, {s, 0, s}};
    for (unsigned k = 0; k < 4; ++k) w.vec(normals + 12 * k, n[k]);
    for (std::uint16_t p = 0; p < 2; ++p) {
        const std::size_t at = prisms + 0x10 * p;
        w.f32(at, 4000 * s);
        w.u16(at + 4, p), w.u16(at + 6, 0), w.u16(at + 8, 1), w.u16(at + 10, 2), w.u16(at + 12, 3);
        w.u16(at + 14, p ? 0x0c : 0x0a);
    }
    w.u32(tree, 0x80000004u);
    w.u16(tree + 6, 1), w.u16(tree + 8, 2), w.u16(tree + 10, 0);
    b.resize(tree + 16);
    return b;
}

// A wall 40 below the solid fall face is in reach of the first fall sensor sphere (radius 100) but
// of no body or wheel sphere, so the kart moves as without it. It holds the fall back until the
// kart, rising off its spawn, takes the sphere out of reach, as at update 9063 of c11r2v0. 130
// below the face it is out of reach from the start, and the kart falls on its fourth update.
void solidFallWall() {
    struct Run {
        std::optional<unsigned> started;
        std::vector<float> heights;
    };
    auto run = [](float wallY) {
        Race race(floorOverWallKcl(wallY), {1000, 140, 1000});
        Run r;
        while (race.tick < 60 && !r.started) {
            const unsigned tick = race.tick;
            race.step({-20000, 3000, -20000});
            r.heights.push_back(race.y());
            if (race.driver.rescue() == Driver::Rescue::falling) r.started = tick;
        }
        return r;
    };
    const auto held = run(60), open = run(-30);
    check(open.started == 3u, "a wall out of reach holds nothing back");
    check(held.started && *held.started > 3, "a wall in the first sensor sphere holds back the solid face fall");
    check(held.heights.size() > open.heights.size() &&
              std::equal(open.heights.begin(), open.heights.end(), held.heights.begin()),
          "the wall touches nothing else");
}

// Square-cornered triangles of side 4000 in triangleKcl's cell: a floor faces up at y = at over x
// and z from 0, a side faces +x at x = at over z and y from 0 (the floor turned by (x, y, z) to
// (y, z, x)).
struct Face {
    bool side;
    float at;
    std::uint16_t attribute;
};
Bytes facesKcl(const std::vector<Face>& faces) {
    const std::size_t vertices = 0x40, normals = vertices + 12 * faces.size(), prisms = normals + 12 * 8,
                      tree = prisms + 0x10 * faces.size();
    Bytes b(tree + 8 + 2 * faces.size());
    Writer w{b};
    w.u32(0, vertices), w.u32(4, normals), w.u32(8, prisms - 0x10), w.u32(12, tree);
    w.f32(16, 300);
    for (unsigned i = 0; i < 3; ++i) w.f32(20 + 4 * i, -1000), w.u32(32 + 4 * i, 0xffffe000u);
    w.u32(44, 13), w.u32(48, 0), w.u32(52, 0);
    const float s = 0.70710678f;
    const Position3 n[8] = {{0, 1, 0}, {0, 0, -1}, {-1, 0, 0}, {s, 0, s}, {1, 0, 0}, {0, -1, 0}, {0, 0, -1}, {0, s, s}};
    for (unsigned k = 0; k < 8; ++k) w.vec(normals + 12 * k, n[k]);
    w.u32(tree, 0x80000004u);
    for (std::uint16_t i = 0; i < faces.size(); ++i) {
        const auto& face = faces[i];
        w.vec(vertices + 12 * i, face.side ? Position3{face.at, 0, 0} : Position3{0, face.at, 0});
        const std::size_t at = prisms + 0x10 * i;
        const std::uint16_t normal = face.side ? 4 : 0;
        w.f32(at, 4000 * s);
        w.u16(at + 4, i), w.u16(at + 6, normal), w.u16(at + 8, normal + 1), w.u16(at + 10, normal + 2);
        w.u16(at + 12, normal + 3), w.u16(at + 14, face.attribute);
        w.u16(tree + 6 + 2 * i, std::uint16_t(i + 1));
    }
    return b;
}

// A type 16 face of the given variant.
constexpr std::uint16_t boundary(unsigned variant) { return std::uint16_t(0x10 | variant << 5); }

// The test kart, dropped from above the floor so that its spawn keeps x, meets a wall facing +x at
// x = 960 with its body sphere (radius 50 at height 50) on its first update and is pushed to
// x = 1010. The fall boundary faces behind the wall, at least 85 from there, are out of the sensor
// sphere's reach (80) and in that of the kart's radius (100). The wall's attribute is 0 for none.
// The update a fall starts on, if any.
std::optional<unsigned> wallFall(std::vector<Face> boundaries, std::uint16_t wall = 0x0c, bool bullet = false,
                                 Position3 start = {1000, 300, 1000}, unsigned updates = 12) {
    boundaries.push_back({false, 100, 0});
    if (wall) boundaries.push_back({true, 960, wall});
    Race race(facesKcl(boundaries), start);
    race::ItemDrive items;
    items.bullet = bullet;
    while (race.tick < updates) {
        const unsigned tick = race.tick;
        race.driver.setItems(items);
        race.step({-20000, 3000, -20000});
        if (race.driver.rescue() == Driver::Rescue::falling) return tick;
    }
    return std::nullopt;
}

// 0x80571634 from instruction 70: a stationary sphere of the kart's radius at its pushed body
// position, after a wall on the last update, starts the fall on a variant 7 deepest type 16 face.
void wallBoundary() {
    check(wallFall({}) == std::nullopt, "the wall alone starts nothing");
    check(wallFall({{true, 915, boundary(7)}}) == 1u,
          "a variant 7 face starts the fall on the update after the wall, not with it");
    check(wallFall({{true, 915, boundary(7)}}, 0, false, {1010, 300, 1000}) == std::nullopt,
          "without a wall the kart's radius sphere does not query");
    check(wallFall({{true, 915, boundary(7)}}, 0x0d) == 1u, "so does a type 13 wall");
    // At y = 296 on its second update, the kart is 103 above a face at y = 193, which the sphere
    // misses at the body position and would touch 6 lower at the sensor's.
    check(wallFall({{false, 193, boundary(7)}}) != 1u, "the sphere stays at the body position");
    for (const unsigned variant : {0u, 1u, 3u, 6u})
        check(wallFall({{true, 915, boundary(variant)}}) == std::nullopt,
              "a variant " + std::to_string(variant) + " face out of the sensor's reach starts nothing");
    check(wallFall({{true, 915, boundary(7)}, {true, 925, boundary(3)}}) == std::nullopt,
          "a shallower variant 7 face behind a deeper variant 3 one starts nothing");
    check(wallFall({{true, 925, boundary(7)}, {true, 915, boundary(3)}}) == 1u,
          "the deepest variant 7 face does, before a shallower one");
    check(wallFall({{true, 915, boundary(7)}}, 0x0c, true) == std::nullopt, "a bullet does not query");

    // The status comes from the body's last update, which a reset or relocation discards.
    Race race(facesKcl({{true, 915, boundary(7)}, {false, 100, 0}, {true, 960, 0x0c}}), {1000, 300, 1000});
    race.step({-20000, 3000, -20000});
    race.driver.reset({1010, 300, 1000}, {0, 0, 0});
    race.step({-20000, 3000, -20000});
    check(race.driver.rescue() == Driver::Rescue::none, "a reset forgets the last update's wall");
}

// The deepest type 16 face of one query, whichever collision file it comes from.
void deepestBoundary() {
    const auto course = facesKcl({{false, 120, boundary(2)}, {false, 100, boundary(7)}});
    const course::CoursePhysics plain(course);
    constexpr float still = std::numeric_limits<float>::infinity();
    const auto face = [](const course::GroundContact& hit) {
        return std::pair{hit.fallBoundary.variant(), hit.fallBoundary.depth};
    };
    check(face(plain.sphere({1000, 150, 1000}, {still, still, still}, 60, 1u << 16)) == std::pair{2u, 30.f},
          "the deeper face, not the variant 7 one");
    check(!plain.sphere({-500, 150, -500}, {still, still, still}, 60, 1u << 16).fallBoundary, "none beside both");
    // A fixed object's file raised by 50 brings a variant 7 face at y = 150, deeper than the course's.
    const auto object = facesKcl({{false, 100, boundary(7)}});
    course::CourseObjects objects;
    objects.fixed.push_back({object, {0, 50, 0}, {0, 0, 0}, {1, 1, 1}});
    const course::CoursePhysics merged(course, objects);
    check(face(merged.sphere({1000, 160, 1000}, {still, still, still}, 60, 1u << 16)) == std::pair{7u, 50.f},
          "an object's deeper face comes through the merge in course space");
}

race::CourseArea fallArea(race::Vec3 position, race::Vec3 scale, float yaw = 0, std::uint8_t priority = 0) {
    race::CourseArea area{};
    area.type = 10;
    area.priority = priority;
    area.position = position;
    area.rotation = {0, yaw, 0};
    area.scale = scale;
    return area;
}

// The first update at rest on plain ground that starts a fall, if any, with the given fall areas
// and lap progress. The marker is far from every area.
std::optional<unsigned> areaFall(const race::CourseRoute& route, bool retro, Position3 start,
                                 std::uint8_t key = 0, std::uint16_t checkpoint = 0, unsigned updates = 40) {
    Race race(triangleKcl(100, 0), start);
    race.driver.useFallAreas(route, retro);
    race.driver.setProgress(checkpoint, key);
    while (race.tick < updates) {
        const unsigned tick = race.tick;
        race.step({-20000, 3000, -20000});
        if (race.driver.rescue() == Driver::Rescue::falling) return tick;
    }
    return std::nullopt;
}

// A fall area (KMP AREA type 10) turned 45 degrees around a kart at rest starts its fall on the
// first update. Unturned or turned the other way, the same box misses the kart.
void fallAreaVolume() {
    const Position3 start{1000, 140, 1000};
    auto turned = [&](float yaw) {
        race::CourseRoute route;
        route.areas.push_back(fallArea({700, 0, 1300}, {.1f, .1f, .01f}, yaw));
        return areaFall(route, false, start);
    };
    check(turned(45) == 0u, "the turned area starts the fall on the first update");
    check(!turned(0) && !turned(-45), "the unturned and opposite boxes miss the kart");
    race::CourseRoute other;
    other.areas.push_back(fallArea({1000, 0, 1000}, {.1f, .1f, .1f}));
    other.areas.back().type = 3;
    check(!areaFall(other, false, start), "other area types do not fall");
}

// Retro Rewind's route 1 area applies at one key checkpoint only (803CBB60), route 255 over a
// checkpoint range. PAL applies both whatever the progress. The fall still lasts 130 updates.
void fallAreaFilter() {
    const Position3 start{1000, 140, 1000};
    race::CourseRoute keyed;
    keyed.areas.push_back(fallArea({1000, 0, 1000}, {.1f, .1f, .1f}));
    keyed.areas.back().route = 1;
    keyed.areas.back().setting2 = 2;
    check(areaFall(keyed, false, start, 1) == 0u, "PAL does not filter");
    check(!areaFall(keyed, true, start, 1), "Retro Rewind rejects another key");
    check(areaFall(keyed, true, start, 2) == 0u, "Retro Rewind takes the key in setting 2");
    race::CourseRoute ranged = keyed;
    ranged.areas.back().route = 255;
    ranged.areas.back().setting1 = 4;
    ranged.areas.back().setting2 = 6;
    check(!areaFall(ranged, true, start, 0, 6) && areaFall(ranged, true, start, 0, 5) == 0u,
          "a checkpoint range ends before setting 2");

    Race race(triangleKcl(100, 0), start);
    race.driver.useFallAreas(keyed, true);
    race.driver.setProgress(0, 2);
    std::optional<unsigned> moved;
    while (race.tick < 300 && !moved) {
        const unsigned tick = race.tick;
        if (race.step({-20000, 3000, -20000})) moved = tick;
    }
    check(moved == 130u, "an area fall from the first update moves the kart 130 updates later");
}

// The course map keeps the last accepted area while it holds the kart, ahead of a higher priority
// one. A rejected area is not kept: a kart that never had an accepted area finds the higher
// priority one each time, and Retro Rewind rejects it.
void fallAreaKept() {
    race::CourseRoute route;
    route.areas.push_back(fallArea({2000, 0, 500}, {.02f, .2f, .02f}, 0, 5));
    route.areas.back().route = 1;
    route.areas.back().setting2 = 7;
    route.areas.push_back(fallArea({1500, 0, 750}, {.2f, .2f, .2f}));
    const Position3 kept{2000, 140, 500}, marker{2000, 400, 500};
    check(!areaFall(route, true, kept, 0, 0, 400), "the higher priority area is rejected each time");

    Race race(triangleKcl(100, 0), {1000, 140, 1000});
    race.driver.useFallAreas(route, true);
    bool first = false, again = false;
    std::optional<unsigned> moved;
    while (race.tick < 600 && !again) {
        const unsigned tick = race.tick;
        if (race.step(marker)) moved = tick;
        first = first || race.driver.rescue() == Driver::Rescue::falling;
        again = moved && race.driver.rescue() == Driver::Rescue::falling;
    }
    check(first && moved, "the lower priority area alone starts the fall");
    check(again, "relocated into both areas, the kept one falls again once lowered");
}

// The sensor's lean uses half the longest reach along the body axis over enabled spheres, apart
// from the overall radius.
void sensorLength() {
    Bytes bsp = vehicleBsp();
    Writer w{bsp};
    auto sphere = [&](unsigned slot, bool enabled, Position3 center, float radius) {
        const std::size_t at = 4 + 24 * slot;
        w.u16(at, enabled), w.vec(at + 4, center), w.f32(at + 16, radius);
    };
    sphere(0, true, {0, 50, -80}, 30);
    sphere(1, true, {120, 40, 20}, 50);
    sphere(2, false, {0, 0, 500}, 40);
    const course::KartGeometry geometry{bsp};
    check(geometry.halfLength == 55, "half the longest enabled reach along z");
    check(geometry.radius == 170, "the overall radius stays the largest reach on any axis");
    check(course::KartGeometry{vehicleBsp()}.halfLength == 25, "a centered sphere reaches its radius");
}

// Retro Rewind's brake drift on the synthetic kart: the first update holding accelerate, brake and
// drift, with or without the dedicated input. True when the dedicated input slowed the kart.
bool brakeDriftSlows(course::SpeedClass speedClass, bool retro, bool setting) {
    const auto kcl = triangleKcl(100, 0);
    const course::CoursePhysics physics(kcl);
    // The kart also accelerates by 1 below half its top speed and keeps full speed on road.
    Bytes karts = parameterTable(true);
    Writer w{karts};
    for (unsigned i = 0; i < 4; ++i) w.f32(4 + 0x24 + 4 * i, i ? .5f : 1);
    for (unsigned i = 0; i < 3; ++i) w.f32(4 + 0x34 + 4 * i, .5f + .2f * float(i));
    w.f32(4 + 0x40, 1), w.f32(4 + 0x44, .5f), w.f32(4 + 0x48, .5f);
    w.f32(4 + 0x70, 1), w.f32(4 + 0xf0, 1);
    const Bytes bsp = vehicleBsp(), drivers = parameterTable(false);
    const course::KartGeometry geometry{bsp};
    const course::DriverStats stats(karts, drivers, 0, 0, speedClass, 0, true, retro, {.brakeDrift = setting});
    auto speed = [&](bool dedicated) {
        Driver driver(physics, geometry, stats, {1000, 140, 1000}, {0, 0, 0});
        for (unsigned i = 0; i < 40; ++i) driver.advance({.racing = true});
        // Drive until the springy kart is on the floor, fast enough that holding accelerate and
        // brake does not spin on the spot.
        for (unsigned i = 0; i < 200 && !(driver.grounded() && driver.state().speed > 15); ++i)
            driver.advance({.accelerate = true, .racing = true});
        check(driver.grounded() && driver.state().speed > 15, "the kart drives on the floor");
        return driver
            .advance({.accelerate = true, .racing = true, .brake = true, .drift = true, .brakeDrift = dedicated})
            .speed;
    };
    return speed(true) < speed(false);
}

void brakeDrift() {
    const course::SpeedClass heavy{1, 5.f / 3, true}, regular{1, 1, false}, trial{1, 1, false, true};
    check(brakeDriftSlows(heavy, true, false), "200cc brake drifts without the setting");
    check(brakeDriftSlows(regular, true, true), "150cc brake drifts with the setting");
    check(!brakeDriftSlows(regular, true, false), "150cc needs the setting");
    check(!brakeDriftSlows(trial, true, true), "a 150cc Time Trial never brake drifts");
    check(!brakeDriftSlows(heavy, false, true), "PAL ignores the dedicated input");
}

// Retro Rewind's 200cc fast fall on the synthetic kart, falling freely for 12 updates. Returns
// the height reached.
float fallHeight(bool retro, bool heavy, float vertical, bool locked = false) {
    const auto kcl = triangleKcl(0, 0);
    const course::CoursePhysics physics(kcl);
    const Bytes bsp = vehicleBsp(), karts = parameterTable(true), drivers = parameterTable(false);
    const course::KartGeometry geometry{bsp};
    const course::DriverStats stats(karts, drivers, 0, 0, {1, heavy ? 5.f / 3 : 1, heavy}, 0, true, retro);
    Driver driver(physics, geometry, stats, {-20000, 3000, -20000}, {0, 0, 0});
    race::ItemDrive items;
    items.action.locked = locked;
    for (unsigned i = 0; i < 12; ++i) {
        driver.setItems(items);
        driver.advance({.racing = true, .vertical = vertical});
    }
    return driver.state().position[1];
}

void fastFall() {
    const float still = fallHeight(true, true, 0);
    check(fallHeight(true, true, 1) < still, "200cc falls faster with the stick up");
    check(fallHeight(true, true, -1) == still, "the stick down does nothing");
    check(fallHeight(true, true, 4) == fallHeight(true, true, 1), "the stick is clamped");
    check(fallHeight(true, true, 1, true) == fallHeight(true, true, 1), "a damage reaction keeps the raw stick");
    check(fallHeight(true, false, 1) == fallHeight(true, false, 0), "150cc has no fast fall");
    check(fallHeight(false, true, 1) == fallHeight(false, true, 0), "PAL has no fast fall");
}

// Water at a fixed level: venice_nami rising 1 per update to 1000 above its placement, which it
// has not left while the race timer stays at zero.
course::CourseObjects seaAt(float level) {
    race::CourseObject nami{};
    nami.id = course::SeaLevel::namiId;
    nami.position = {0, level, 0};
    nami.settings = {100, 0, 1000, 0, 0, 0, 0, 0};
    course::CourseObjects objects;
    objects.sea = course::SeaLevel::make(nami);
    return objects;
}

// 0x8058677C on the lowest tire: wet strictly below the level, out of bounds strictly more than
// 260 below, and a speed factor eased toward the type 3 surface's over the first 100 of depth.
void seaContacts() {
    using course::seaContact;
    const auto dry = seaContact(500, 500, false, .4f);
    check(!dry.wet && !dry.falls && !dry.speedFactor, "a tire at the level is dry");
    const auto touch = seaContact(500, std::nextafter(500.f, 0.f), false, .4f);
    check(touch.wet && touch.speedFactor && *touch.speedFactor > .99f, "just under is wet and barely slower");
    const auto half = seaContact(500, 450, false, .4f);
    check(half.speedFactor == 1 - (1 - .4f) * .5f, "50 deep goes half way");
    const float bottomed = 1 - (1 - .4f) * 1.f;
    check(seaContact(500, 400, false, .4f).speedFactor == bottomed, "100 deep takes the surface's factor");
    check(seaContact(500, 300, false, .4f).speedFactor == bottomed, "deeper stays there");
    const auto edge = seaContact(500, 240, false, .4f);
    check(edge.wet && !edge.falls, "260 deep is not out of bounds");
    const auto deep = seaContact(500, std::nextafter(240.f, 0.f), false, .4f);
    check(deep.wet && deep.falls && deep.speedFactor == bottomed, "deeper than 260 falls and still slows");
    const auto resisted = seaContact(500, 200, true, .4f);
    check(resisted.wet && resisted.falls && !resisted.speedFactor, "resistance keeps only the slowdown off");
    check(seaContact(500, 600, true, .4f).wet == false, "above is dry");
}

// The tire bottom is the corrected hub less the tire radius: a resting synthetic kart's tires
// touch the floor at 100. The first update has no wheel pass before it and checks nothing.
void seaTireBottom() {
    const Position3 start{1000, 140, 1000};
    Race under(triangleKcl(100, 0), start, seaAt(100.5f)), over(triangleKcl(100, 0), start, seaAt(99.5f));
    Race flooded(triangleKcl(100, 0), start, seaAt(200));
    flooded.step({});
    check(!flooded.driver.wet(), "no check before the first wheel pass");
    flooded.step({});
    check(flooded.driver.wet(), "the second update sees the first wheel pass");
    for (unsigned i = 0; i < 40; ++i) under.step({}), over.step({});
    check(under.driver.wet() && !over.driver.wet(), "the resting tire bottom lies between 99.5 and 100.5");
    Race plain(triangleKcl(100, 0), start);
    for (unsigned i = 0; i < 40; ++i) plain.step({});
    check(!plain.driver.wet(), "a course without water is never wet");
    check(plain.driver.state().position == over.driver.state().position, "dry water changes nothing");
}

// Deeper than 260 starts the fall in the update's controls, before the collision checks, and the
// kart moves 130 updates later (190 in a battle). The relocation clears the tire bottom, so
// neither the lowering nor its release update tests the water.
void seaFall() {
    const Position3 start{1000, 140, 1000}, marker{1000, 3000, 1000};
    const auto fall = [&](float level, bool battle) {
        Race race(triangleKcl(100, 0), start, seaAt(level));
        if (battle) race.driver.useBattleFalls();
        std::optional<unsigned> started, moved;
        bool wetWhileLowered = false, landing = false;
        while (race.tick < 400) {
            const unsigned tick = race.tick;
            const auto before = race.driver.rescue();
            if (race.step(marker)) {
                if (moved) break;
                moved = tick;
            }
            if (!started && before == Driver::Rescue::none && race.driver.rescue() == Driver::Rescue::falling)
                started = tick;
            if (moved && race.driver.rescue() == Driver::Rescue::lowering && race.driver.wet()) wetWhileLowered = true;
            if (moved && race.driver.rescue() == Driver::Rescue::landing) {
                landing = true;
                wetWhileLowered = wetWhileLowered || race.driver.wet();
                break;
            }
        }
        return std::tuple{started, moved, wetWhileLowered, landing};
    };
    const auto [started, moved, lowered, released] = fall(100 + 261, false);
    check(started == 1u, "the second update starts the fall");
    check(moved && started && *moved == *started + 130, "relocated 130 updates later");
    check(!lowered && released, "the lowered kart tests no water, nor does its release");
    const auto battle = fall(100 + 261, true);
    const auto battleStart = std::get<0>(battle), battleMoved = std::get<1>(battle);
    check(battleStart == 1u && battleMoved && *battleMoved == 1 + 190, "a battle kart falls 190 updates");
    const auto shallow = fall(100 + 250, false);
    check(!std::get<0>(shallow) && !std::get<1>(shallow), "250 deep only slows");
}

// 0x8057BFD4: the soft speed limit is capped at the hard limit before the speed is. In 150cc,
// vehicle 14 with driver row 4 has top speed 86.13, so a mushroom targets 120.58, yet the speed
// stops at 120. After the boost the limit steps down 3 per update from 120, not from 120.58.
void hardSpeedCap(const std::filesystem::path& files) {
    const auto common = loadArchive(files / "Race/Common.szs");
    const auto& karts = common.at("kartParam.bin");
    constexpr unsigned vehicle = 14;
    const course::KartGeometry geometry(common.at(std::string(course::vehicleBsp(vehicle))),
                                        common.at("bikePartsDispParam.bin"), vehicle, karts);
    const course::DriverStats stats(karts, common.at("driverParam.bin"), vehicle, 4, {});
    check(stats.topSpeed * 1.4f > stats.hardSpeedLimit, "the mushroom target passes the hard limit");
    const auto kcl = triangleKcl(100, 0);
    const course::CoursePhysics physics(kcl);
    Driver driver(physics, geometry, stats, {200, 200, 200}, {0, 0, 0});
    for (unsigned i = 0; i < 40; ++i) driver.advance({.racing = true});
    driver.itemBoost(30);
    std::vector<float> speeds;
    bool grounded = true;
    for (unsigned i = 0; i < 34; ++i) {
        speeds.push_back(driver.advance({.accelerate = true, .racing = true}).speed);
        grounded = grounded && driver.grounded();
    }
    check(grounded, "the kart stays on the floor");
    const float fastest = *std::max_element(speeds.begin(), speeds.end());
    check(fastest == stats.hardSpeedLimit, "the boost stops at the hard limit, not " + std::to_string(fastest));
    const auto capped = std::find(speeds.rbegin(), speeds.rend(), stats.hardSpeedLimit);
    const bool sampled = capped != speeds.rend() && capped - speeds.rbegin() >= 3;
    check(sampled, "the boost ends at the hard limit within the sampled updates");
    if (!sampled) return;
    const auto last = capped.base();
    check(last[0] == 117 && last[1] == 114 && last[2] == 111,
          "the limit decays from the hard limit: " + std::to_string(last[0]) + " " + std::to_string(last[1]) + " " +
              std::to_string(last[2]));
}

// A real kart accelerating from a standstill in water. The limit eases toward the type 3 factor
// over the first 100 of depth: 150 deep stops at that factor of top speed, while the dry run
// and one 50 deep pass it. A Mega, Bullet or Thunder Cloud, or off-road immunity, keeps the dry
// speeds although the kart is wet.
void seaSlowdown(const std::filesystem::path& files) {
    const auto common = loadArchive(files / "Race/Common.szs");
    const auto& karts = common.at("kartParam.bin");
    constexpr unsigned vehicle = 14;
    const course::KartGeometry geometry(common.at(std::string(course::vehicleBsp(vehicle))),
                                        common.at("bikePartsDispParam.bin"), vehicle, karts);
    const course::DriverStats stats(karts, common.at("driverParam.bin"), vehicle, 4, {});
    check(stats.surfaceSpeed[3] < stats.surfaceSpeed[0], "type 3 is slower than road");
    const auto kcl = triangleKcl(100, 0);
    // Straight along +z at full throttle after settling. Returns the speed of each update.
    const auto drive = [&](std::optional<float> depth, bool proof, unsigned boost, unsigned updates) {
        const course::CoursePhysics physics(kcl, depth ? seaAt(100 + *depth) : course::CourseObjects{});
        Driver driver(physics, geometry, stats, {200, 200, 200}, {0, 0, 0});
        for (unsigned i = 0; i < 40; ++i) driver.advance({.racing = true});
        if (boost) driver.itemBoost(boost);
        std::vector<float> speeds;
        bool wet = true, grounded = true;
        for (unsigned i = 0; i < updates; ++i) {
            race::ItemDrive items;
            items.surfaceProof = proof;
            driver.setItems(items);
            speeds.push_back(driver.advance({.accelerate = true, .racing = true}).speed);
            wet = wet && driver.wet();
            grounded = grounded && driver.grounded();
        }
        check(grounded && driver.rescue() == Driver::Rescue::none, "the kart drives on the floor");
        check(wet == depth.has_value(), "wet exactly in water");
        return speeds;
    };
    const auto fastest = [](const std::vector<float>& speeds) { return *std::max_element(speeds.begin(), speeds.end()); };
    const auto dry = drive({}, false, 0, 150);
    const float limit = stats.topSpeed * (1.f * (1 - (1 - stats.surfaceSpeed[3]) * 1.f));
    check(fastest(drive(150, false, 0, 150)) == limit, "150 deep stops at the type 3 limit");
    check(fastest(dry) > limit && fastest(drive(50, false, 0, 150)) > limit, "dry and 50 deep pass it");
    check(drive(150, true, 0, 150) == dry, "a Mega, Bullet or Thunder Cloud keeps the dry speeds");
    check(drive(150, false, 25, 25) == drive({}, false, 25, 25), "off-road immunity keeps them too");
}

// 0x8057E804: a manual bike entering a drift in the air goes through 0x80588B30 to 0x805883C4,
// which clears the lift decay even after the wheelie was lowered. The lift then restarts its
// decay, so the nose stays higher than in the same flight without the drift. Without a wheelie
// the drift entry leaves the flight unchanged.
void airDriftLift(const std::filesystem::path& files) {
    const auto common = loadArchive(files / "Race/Common.szs");
    const auto& karts = common.at("kartParam.bin");
    constexpr unsigned vehicle = 22;
    const course::KartGeometry geometry(common.at(std::string(course::vehicleBsp(vehicle))),
                                        common.at("bikePartsDispParam.bin"), vehicle, karts);
    const course::DriverStats stats(karts, common.at("driverParam.bin"), vehicle, 4, {}, 0, false);
    const auto kcl = triangleKcl(1000, 0);
    const course::CoursePhysics physics(kcl);
    // The bike drives along +z off the triangle's edge x + z = 4000. A wheelie is raised once fast
    // enough and lowered just before the edge. The stick turns from the first airborne update on
    // and the drift is pressed on the third. Returns the forward axis's height per airborne update.
    auto fly = [&](bool wheelie, bool drift) {
        Driver driver(physics, geometry, stats, {200, 1100, 200}, {0, 0, 0});
        for (unsigned i = 0; i < 40; ++i) driver.advance({.racing = true});
        std::vector<float> heights;
        std::optional<unsigned> raised;
        bool lowered = false;
        for (unsigned i = 0; i < 400 && heights.size() < 20; ++i) {
            const auto& state = driver.state();
            const float edge = 4000 - state.position[0] - state.position[2];
            course::DriverInput input{.accelerate = true, .racing = true};
            if (!heights.empty()) input.steering = .5f;
            if (drift && heights.size() == 2) input.drift = true;
            if (wheelie && !raised && state.speedRatio > .4f) {
                input.trick = 1;
                raised = i;
            } else if (raised && !lowered && i > *raised + 21 && edge < 4 * state.speed) {
                check(state.wheelie && driver.grounded(), "the wheelie is lowered on the ground");
                input.trick = 2;
                lowered = true;
            }
            const auto& moved = driver.advance(input);
            if (!heights.empty() || (!driver.grounded() && 4000 - moved.position[0] - moved.position[2] < 0))
                heights.push_back(moved.forward[1]);
        }
        check(heights.size() == 20 && lowered == wheelie, "the bike leaves the edge");
        return heights;
    };
    check(fly(false, false) == fly(false, true), "without a wheelie the air drift entry changes nothing");
    const auto plain = fly(true, false), drifted = fly(true, true);
    if (plain.size() != 20 || drifted.size() != 20) return;
    check(std::equal(plain.begin(), plain.begin() + 2, drifted.begin()), "the flights match before the drift");
    bool higher = true;
    for (unsigned i = 3; i < 20; ++i) higher = higher && drifted[i] > plain[i];
    check(higher, "the air drift entry restarts the lowered wheelie's lift decay");
}
}  // namespace

int main(int argc, char** argv) {
    belowZero();
    boundaryFirst();
    cannon();
    routeTrigger();
    solidFallCount();
    solidFallFace();
    solidFallWall();
    wallBoundary();
    deepestBoundary();
    fallAreaVolume();
    fallAreaFilter();
    fallAreaKept();
    sensorLength();
    brakeDrift();
    fastFall();
    seaContacts();
    seaTireBottom();
    seaFall();
    if (argc >= 2) {
        hardSpeedCap(argv[1]);
        seaSlowdown(argv[1]);
        airDriftLift(argv[1]);
    }
    if (failures) {
        std::cerr << failures << " rescue check(s) failed\n";
        return 1;
    }
    std::cout << "rescue checks passed\n";
}
