// Checks of the Retro Rewind course extensions: conditions, per-racer presence, path groups,
// indexed resources and scoped collision queries, on synthetic routes and collision files.
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>
#include <utility>

#include "course_assets.hpp"
#include "course_extensions.hpp"
#include "course_objects.hpp"
#include "course_physics.hpp"
#include "physics_math.hpp"
#include "route.hpp"
#include "suspension.hpp"
#include "table_trig.hpp"

namespace {
using namespace native;
using course::ObjectConditions;
using course::ObjectPresence;
using course::PathGroups;
using course::RaceStanding;
using course::math::operator+;
using course::math::operator-;

int failures = 0;
void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        std::cerr << "FAIL " << what << "\n";
    }
}

std::uint16_t presenceBits(unsigned mode, unsigned low, unsigned high) {
    return std::uint16_t(1 | mode << 3 | low << 6 | high << 9);
}

race::CourseObject object(std::uint16_t id, std::uint16_t presence, std::uint16_t reference = 0) {
    race::CourseObject o{};
    o.id = id;
    o.presence = presence;
    o.reference = reference;
    o.scale = {1, 1, 1};
    return o;
}

race::CourseRoute routeWith(std::vector<race::CourseObject> objects, std::uint8_t laps = 3, unsigned checkpoints = 16) {
    race::CourseRoute route;
    route.objects = std::move(objects);
    route.stage.laps = laps;
    route.checkpoints.resize(checkpoints);
    return route;
}

Archive marked(std::initializer_list<const char*> names) {
    Archive archive;
    for (const auto* name : names) archive[name] = {};
    return archive;
}

RaceStanding onLap(std::uint16_t lap) { return {lap, 0, float(lap)}; }

void markers() {
    const auto route = routeWith({object(537, presenceBits(1, 1, 1))});
    check(!ObjectConditions(route, {}).enabled(), "no enable.cobj, no conditions");
    check(ObjectConditions(route, marked({"enable.cobj"})).enabled(), "empty enable.cobj member counts");
    check(ObjectConditions(route, marked({"Enable.COBJ"})).enabled(), "marker matched without case");
    check(!ObjectConditions(route, marked({"enable.rgrp"})).enabled(), "enable.rgrp alone leaves objects alone");
    check(!PathGroups(route, marked({"enable.cobj"})).enabled(), "enable.cobj alone leaves paths alone");
    check(PathGroups(route, marked({"enable.rgrp"})).enabled(), "empty enable.rgrp member counts");
    // Mode 0 and 7 rows are not conditions, and a course with only those has none.
    const auto neutral = routeWith({object(1, 1), object(2, presenceBits(7, 1, 1))});
    check(!ObjectConditions(neutral, marked({"enable.cobj"})).enabled(), "modes 0 and 7 are no condition");
}

void lapModes() {
    const auto marker = marked({"enable.cobj"});
    // Row 0 on the second lap only, row 1 off then, row 2 wraps from lap 3 to lap 1.
    const auto route = routeWith({object(537, presenceBits(1, 1, 1)), object(537, presenceBits(3, 1, 1)),
                                  object(508, presenceBits(1, 2, 0))});
    const ObjectConditions rules(route, marker);
    const bool second[] = {false, false, true, false, false, true, false};  // current laps 0 to 6, 3 laps
    for (std::uint16_t lap = 0; lap < 7; ++lap) {
        check(rules.shows(0, onLap(lap)) == second[lap], "lap mode at current lap " + std::to_string(lap));
        check(rules.shows(1, onLap(lap)) == !second[lap], "inverted lap mode at current lap " + std::to_string(lap));
        check(rules.shows(2, onLap(lap)) == !second[lap], "reversed interval wraps at lap " + std::to_string(lap));
    }
    // Without a lap count the zero-based lap stops at 7.
    const auto open = routeWith({object(537, presenceBits(1, 7, 7))}, 0);
    const ObjectConditions endless(open, marker);
    check(!endless.shows(0, onLap(7)) && endless.shows(0, onLap(8)) && endless.shows(0, onLap(40)),
          "unknown lap count clamps the lap");
    // More than eight laps wrap at eight.
    const ObjectConditions many(routeWith({object(537, presenceBits(1, 0, 0))}, 12), marker);
    check(many.shows(0, onLap(9)) && !many.shows(0, onLap(8)), "lap count clamped to eight");
    check(rules.shows(5, onLap(2)), "rows past the table are present");
}

void checkpointModes() {
    const auto marker = marked({"enable.cobj"});
    const auto route = routeWith({object(1, presenceBits(2, 2, 3)), object(1, presenceBits(4, 2, 3))}, 3, 16);
    const ObjectConditions rules(route, marker);
    // Sixteen checkpoints: 4 to 7 are eighths 2 and 3.
    for (std::uint16_t id = 0; id < 20; ++id) {
        const bool inside = id >= 4 && id <= 7;
        const RaceStanding at{1, id, 1};
        check(rules.shows(0, at) == inside, "checkpoint sector at " + std::to_string(id));
        check(rules.shows(1, at) == !inside, "inverted checkpoint sector at " + std::to_string(id));
    }
    check(ObjectConditions(routeWith({object(1, presenceBits(2, 0, 0))}, 3, 15), marker).shows(0, {1, 1, 1}),
          "sector truncates (1 * 8 / 15 = 0)");
    check(!ObjectConditions(routeWith({object(1, presenceBits(2, 0, 0))}, 3, 15), marker).shows(0, {1, 2, 1}),
          "sector truncates (2 * 8 / 15 = 1)");
    const ObjectConditions none(routeWith({object(1, presenceBits(4, 0, 7))}, 3, 0), marker);
    check(none.shows(0, {1, 3, 1}), "no checkpoints leaves even an inverted row on");
}

void progressModes() {
    const auto marker = marked({"enable.cobj"});
    // Lap 1 from 50 hundredths through lap 2 at 20 hundredths: 150 to 220.
    const auto route = routeWith({object(1, presenceBits(5, 1, 2), 50 << 8 | 20), object(1, presenceBits(6, 1, 2), 50 << 8 | 20)});
    const ObjectConditions rules(route, marker);
    const auto at = [](float completion) { return RaceStanding{1, 0, completion}; };
    check(!rules.shows(0, at(2.49f)) && rules.shows(0, at(2.5f)), "progress low endpoint is inclusive");
    check(rules.shows(0, at(3.2f)) == (int(100.f * (3.2f - 1.f)) <= 220), "progress high endpoint in single precision");
    check(rules.shows(0, at(3.2099f)) && !rules.shows(0, at(3.21f)), "progress truncates hundredths");
    check(rules.shows(1, at(2.49f)) && !rules.shows(1, at(2.5f)), "inverted progress");
    // Three laps: completion 4.6 is 360 hundredths, 60 after the remainder.
    const ObjectConditions first(routeWith({object(1, presenceBits(5, 0, 0), 50 << 8 | 70)}), marker);
    check(first.shows(0, at(4.6f)) && !first.shows(0, at(4.75f)), "progress wraps by the lap count");
    check(!first.shows(0, at(0.2f)) && !first.shows(0, at(-3)), "progress below one is zero");
    // Endpoints cap their hundredths at 100 and the sum at 799.
    const ObjectConditions capped(routeWith({object(1, presenceBits(5, 7, 7), 200 << 8 | 255)}, 0), marker);
    check(capped.shows(0, at(20)) && !capped.shows(0, at(8.98f)), "unknown laps cap progress at 9, then 799");
    // A reversed interval wraps across the 800 units.
    const ObjectConditions wrap(routeWith({object(1, presenceBits(5, 2, 0), 90 << 8 | 10)}), marker);
    check(wrap.shows(0, at(3.95f)) && wrap.shows(0, at(1.05f)) && !wrap.shows(0, at(2)), "progress wrap");
}

void presence() {
    const auto marker = marked({"enable.cobj"});
    // Row 0 only on the second lap, row 1 only on the first, row 2 plain.
    const auto route = routeWith({object(537, presenceBits(1, 1, 1)), object(537, presenceBits(1, 0, 0)), object(537, 1)});
    const ObjectConditions rules(route, marker);
    const std::array<RaceStanding, 3> racers{onLap(1), onLap(2), onLap(1)};

    // A race: the broad search follows racer 0's screen.
    const auto race = rules.presence(racers, 1, 0);
    check(!race.collides(0, 1), "a race drops row 0 for all while the screen's racer is before it");
    check(!race.collides(0) && !race.drawn(0), "unscoped and drawn follow the screen");
    check(race.collides(1, 0) && !race.collides(1, 1) && race.collides(1, 2), "row 1 per racer");
    check(race.collides(1) && race.drawn(1), "row 1 broad and drawn");
    check(race.collides(2, 1) && race.drawn(2), "plain rows stay");
    check(race.collides(1, 7) && race.collides(1, 30), "racers past the field see rows the broad search keeps");

    // A Time Trial: every human and ghost counts, drawing follows the camera racer.
    const auto trial = rules.presence(std::span(racers).first(2), 3, 0);
    check(trial.collides(0, 1) && !trial.collides(0, 0), "ghost ahead keeps row 0 for itself only");
    check(trial.collides(0) && !trial.drawn(0), "broad keeps row 0, camera hides it");
    const auto watched = rules.presence(std::span(racers).first(2), 3, 1);
    check(watched.drawn(0) && !watched.drawn(1), "camera on the other racer");

    // No viewer: the broad search keeps everything.
    const auto none = rules.presence(racers, 0, 0);
    check(none.collides(0) && none.collides(0, 1) && !none.collides(0, 0), "no viewers");

    // No marker: empty presence.
    const auto off = ObjectConditions(route, {}).presence(racers, 1, 0);
    check(off.collides(0, 0) && off.collides(1, 1) && off.drawn(0), "no marker, everything present");
}

void paths() {
    race::CourseRoute route;
    route.stage.laps = 3;
    // Groups of two points each. Group 1 closed on lap 0, group 2 closed except on lap 1 (bit 9),
    // group 3 only bit 0, group 4 bit 9 alone.
    const std::uint16_t settings[] = {0, 1 << 1, 0x200 | 1 << 2, 1, 0x200};
    for (std::uint8_t g = 0; g < 5; ++g) {
        race::RouteGroup group{};
        group.start = std::uint8_t(2 * g);
        group.count = 2;
        group.previous.fill(255);
        group.next.fill(255);
        group.setting = settings[g];
        route.enemyGroups.push_back(group);
        route.itemGroups.push_back(group);
    }
    const PathGroups groups(route, marked({"enable.rgrp"}));
    const std::uint8_t links[] = {8, 2, 4, 6};
    using V = std::vector<std::uint8_t>;
    check(groups.open(PathGroups::Kind::enemy, links, 0) == V{8, 6}, "lap 0 closes groups 1 and 2, keeping order");
    check(groups.open(PathGroups::Kind::enemy, links, 1) == V{8, 2, 4, 6}, "lap 1 opens group 2 by bit 9");
    check(groups.open(PathGroups::Kind::item, links, 2) == V{8, 2, 6}, "item links follow the same masks");
    const std::uint8_t closed[] = {2, 4};
    check(groups.open(PathGroups::Kind::enemy, closed, 0) == V{2, 4}, "all closed falls back to every link");
    check(groups.open(PathGroups::Kind::enemy, std::span<const std::uint8_t>{}, 0).empty(), "no links");
    check(PathGroups(route, {}).open(PathGroups::Kind::enemy, links, 0) == V{8, 2, 4, 6}, "no marker");
    check(groups.lap(onLap(0)) == 0 && groups.lap(onLap(1)) == 0 && groups.lap(onLap(2)) == 1 &&
              groups.lap(onLap(4)) == 0,
          "path lap");
    // A point listed by two groups takes the later setting.
    auto overlap = route;
    overlap.enemyGroups[0].count = 3;  // point 2 is also group 1's
    overlap.enemyGroups[1].setting = 0;
    overlap.enemyGroups[0].setting = 1 << 1;
    const std::uint8_t two[] = {2, 0};
    check(PathGroups(overlap, marked({"enable.rgrp"})).open(PathGroups::Kind::enemy, two, 0) == V{2},
          "the last listing group wins");
}

void resources() {
    // Singapore-like: three numbered files. Mansion-like: three numbered and a plain fourth.
    auto route = routeWith({object(537, 1), object(101, 1), object(537, 0), object(537, 1), object(537, 1)});
    const auto archive = marked({"DemoCol.kcl", "DemoCol_0.kcl", "DemoCol_1.kcl", "democol_2.KCL", "DemoCol_0.brres"});
    using course::indexedResource;
    check(indexedResource(route, 0, "DemoCol", ".kcl", archive) == "DemoCol_0", "first placement");
    check(indexedResource(route, 2, "DemoCol", ".kcl", archive) == "DemoCol_1", "absent rows still count");
    check(indexedResource(route, 3, "DemoCol", ".kcl", archive) == "DemoCol_2", "matched without case");
    check(indexedResource(route, 4, "DemoCol", ".kcl", archive) == "DemoCol", "missing index keeps the plain name");
    check(indexedResource(route, 0, "DemoCol", ".brres", archive) == "DemoCol_0", "model on its own");
    check(indexedResource(route, 2, "DemoCol", ".brres", archive) == "DemoCol", "model and collision independent");
    check(indexedResource(route, 1, "itembox", ".brres", archive) == "itembox", "other IDs keep their names");
    // Trailing digits after an underscore are replaced, other digits kept.
    const auto numbered = marked({"Piece_0.kcl", "VolcanoPiece3_0.kcl", "_5_0.kcl"});
    check(indexedResource(route, 0, "Piece_12", ".kcl", numbered) == "Piece_0", "replace _digits");
    check(indexedResource(route, 0, "VolcanoPiece3", ".kcl", numbered) == "VolcanoPiece3_0", "append after digits");
    check(indexedResource(route, 0, "_5", ".kcl", numbered) == "_5_0", "an underscore alone is no stem");
    check(indexedResource(route, 0, "-", ".kcl", marked({"-_0.kcl"})) == "-", "a dash stays");
    const std::string longStem(58, 'a');
    check(indexedResource(route, 0, longStem, ".kcl", marked({(longStem + "_0.kcl").c_str()})) == longStem,
          "names past 63 characters keep the plain stem");
}

// A KCL with one triangle (0,0,0), (4000,0,0), (0,0,4000) facing up, by default a type 0 floor,
// in a single 8192 cell.
Bytes floorKcl(std::uint16_t attribute = 0) {
    Bytes b(0x200);
    const auto put32 = [&](std::size_t at, std::uint32_t v) {
        for (unsigned i = 0; i < 4; ++i) b[at + i] = std::uint8_t(v >> (24 - 8 * i));
    };
    const auto putF = [&](std::size_t at, float v) { put32(at, std::bit_cast<std::uint32_t>(v)); };
    const auto put16 = [&](std::size_t at, std::uint16_t v) { b[at] = std::uint8_t(v >> 8), b[at + 1] = std::uint8_t(v); };
    const std::size_t vertices = 0x40, normals = 0x4c, prisms = 0x7c, tree = 0x8c;
    put32(0, vertices), put32(4, normals), put32(8, prisms - 0x10), put32(12, tree);
    putF(16, 300);
    for (unsigned i = 0; i < 3; ++i) putF(20 + 4 * i, -1000), put32(32 + 4 * i, 0xffffe000u);
    put32(44, 13), put32(48, 0), put32(52, 0);
    // One vertex, then the face normal and three edge normals.
    for (unsigned i = 0; i < 3; ++i) putF(vertices + 4 * i, 0);
    const float s = 0.70710678f;
    const float n[4][3] = {{0, 1, 0}, {0, 0, -1}, {-1, 0, 0}, {s, 0, s}};
    for (unsigned k = 0; k < 4; ++k)
        for (unsigned i = 0; i < 3; ++i) putF(normals + 12 * k + 4 * i, n[k][i]);
    putF(prisms, 4000 * s);
    put16(prisms + 4, 0), put16(prisms + 6, 0), put16(prisms + 8, 1), put16(prisms + 10, 2), put16(prisms + 12, 3);
    put16(prisms + 14, attribute);
    put32(tree, 0x80000004u);  // a leaf whose list starts after the halfword at 4
    put16(tree + 6, 1), put16(tree + 8, 0);
    b.resize(tree + 16);
    return b;
}

void queries() {
    const auto kcl = floorKcl();
    // The course floor sits far away. Rows 0 and 1 are the same floor at x = z = 10000 and at
    // x = z = 20000, on the second lap only and on every lap.
    auto route = routeWith({object(537, presenceBits(1, 1, 1)), object(537, 1)});
    route.objects[0].position = {10000, 0, 10000};
    route.objects[1].position = {20000, 0, 20000};
    course::CourseAssets assets;
    assets.members["DemoCol.kcl"] = kcl;
    assets.members["DemoCol_1.kcl"] = kcl;
    assets.members["enable.cobj"] = {};
    const auto objects = course::loadCourseObjects(assets, route, true);
    check(objects.fixed.size() == 2 && objects.fixed[0].row == 0 && objects.fixed[1].row == 1, "rows kept");
    check(objects.fixed[1].kcl.data() == assets.members.at("DemoCol_1.kcl").data(), "indexed collision chosen");
    check(objects.fixed[0].kcl.data() == assets.members.at("DemoCol.kcl").data(), "plain collision fallback");
    check(course::loadCourseObjects(assets, route).fixed[1].kcl.data() == assets.members.at("DemoCol.kcl").data(),
          "PAL never indexes");

    course::Position3 far{-40000, 0, -40000};
    course::CoursePhysics physics(kcl, objects);
    const ObjectConditions rules(route, assets.members);
    const std::array<RaceStanding, 2> standings{onLap(2), onLap(1)};  // racer 0 on lap 2, racer 1 on lap 1
    physics.setPresence(rules.presence(standings, 3, 0));
    const course::Position3 center{10500, 50, 10500}, previous{10500, 60, 10500};
    const course::CourseQuery ahead(physics, 0), behind(physics, 1);
    check(ahead.sphere(center, previous, 100).floorDepth > 49, "racer on lap 2 hits row 0");
    check(!behind.sphere(center, previous, 100), "racer on lap 1 passes through row 0");
    check(physics.sphere(center, previous, 100).floorDepth > 49, "unscoped query sees the broad row");
    const course::Position3 plain{20500, 50, 20500};
    check(behind.sphere(plain, {20500, 60, 20500}, 100).floorDepth > 49, "plain rows hit every racer");
    check(!ahead.sphere(far, far, 100), "nothing elsewhere");

    // A wheel probe goes through the same scope.
    course::WheelGeometry wheel{{0, 0, 0}, 1, 1, 40, 60, 60};
    const course::Transform3 pose{1, 0, 0, 10500, 0, 1, 0, 70, 0, 0, 1, 10500};
    course::WheelState hub;
    hub.reset(wheel, pose);
    hub.initial = false;  // the full contact radius, 30 into the floor
    check(bool(course::Suspension::cast(ahead, wheel, hub, pose).contact), "wheel of the racer ahead lands");
    check(!course::Suspension::cast(behind, wheel, hub, pose).contact, "wheel of the racer behind does not");

    // A race whose screen racer is behind drops the row for everyone.
    physics.setPresence(rules.presence(standings, 2, 1));
    check(!ahead.sphere(center, previous, 100) && !physics.sphere(center, previous, 100),
          "the broad search follows the screen's racer");
    // A presence change never needs another advance, and an empty one restores everything.
    physics.setPresence({});
    check(behind.sphere(center, previous, 100).floorDepth > 49, "empty presence");
}

// What rests on a moving drivable object comes from the query's own deepest floor
// (GroundContact::support), and keeps its place in that object's collision frame. A deeper fixed
// floor, a moving wall, a hidden object or the mask leaves it with none.
void supports() {
    const auto kcl = floorKcl(), wall = floorKcl(12);
    const auto stationary = [](course::Position3 p) {
        const float inf = std::numeric_limits<float>::infinity();
        return std::pair{p, course::Position3{inf, inf, inf}};
    };
    const auto rockAt = [](float x, float z) {
        const std::array<std::uint16_t, 8> settings{0, 200, 300, 0, 200, 0, 0, 0};
        return *course::Platform::make(503, {x, 0, z}, {}, {1, 1, 1}, settings);
    };
    // Row 0 is on the second lap only; the other rows are plain.
    auto route = routeWith({object(503, presenceBits(1, 1, 1)), object(503, 1), object(503, 1), object(503, 1),
                            object(537, 1), object(537, 1), object(537, 1)});
    const ObjectConditions rules(route, marked({"enable.cobj"}));
    course::CourseObjects objects;
    objects.platforms.push_back({rockAt(10000, 10000), kcl, 0});
    objects.platforms.push_back({rockAt(30000, 30000), kcl, 1});  // under a fixed floor 20 higher
    objects.platforms.push_back({rockAt(40000, 40000), kcl, 2});  // over a fixed floor 20 lower
    objects.platforms.push_back({rockAt(50000, 50000), wall, 3});
    objects.fixed.push_back({kcl, {20000, 0, 20000}, {}, {1, 1, 1}, 4});
    const auto start = [&](std::size_t i) { return objects.platforms[i].platform.position({}); };
    objects.fixed.push_back({kcl, start(1) + course::Position3{0, 20, 0}, {}, {1, 1, 1}, 5});
    objects.fixed.push_back({kcl, start(2) - course::Position3{0, 20, 0}, {}, {1, 1, 1}, 6});
    course::CoursePhysics physics(kcl, objects);
    const auto on = [&](std::size_t i) { return start(i) + course::Position3{500, 50, 500}; };
    const auto query = [&](course::Position3 p, std::uint32_t mask = course::CoursePhysics::kartMask) {
        const auto [center, previous] = stationary(p);
        return physics.sphere(center, previous, 100, mask);
    };

    const auto first = query(on(0));
    check(first.support == std::size_t{0} && first.floorDepth > 49, "a rock supports");
    check(query({20500, 50, 20500}) && !query({20500, 50, 20500}).support && !query({500, 50, 500}).support,
          "fixed objects and the course carry nothing");
    const auto covered = query(on(1));
    check(covered.floorDepth > 69 && !covered.support, "a deeper fixed floor wins over a shallower rock");
    const auto over = query(on(2));
    check(over.floorDepth < 51 && over.support == std::size_t{2}, "a rock over a lower fixed floor supports");
    const auto walled = query(on(3));
    check((walled.types & 1u << 12) && !walled.support, "a moving wall supports nothing");
    check(!query(on(0), 0), "the mask applies");

    physics.setPresence(rules.presence(std::array<RaceStanding, 2>{onLap(2), onLap(1)}, 3, 0));
    const auto [center, previous] = stationary(on(0));
    check(course::CourseQuery(physics, 0).sphere(center, previous, 100).support == std::size_t{0} &&
              !course::CourseQuery(physics, 1).sphere(center, previous, 100).support,
          "a hidden rock supports nothing for that racer");
    physics.setPresence(rules.presence(std::array<RaceStanding, 2>{onLap(1), onLap(2)}, 1, 0));
    check(!query(on(0)), "a rock the broad search hides supports nothing");
    physics.setPresence({});

    const auto landed = physics.supportFrame(0);
    const course::Position3 box{on(0)[0], on(0)[1] + 180, on(0)[2]};
    const course::ObjectClock clock{50, 50};
    physics.advance(clock);
    const auto moved = objects.platforms[0].platform.position(clock);
    const auto carried = physics.supportFrame(0).toCourse(landed.toLocal(box));
    bool kept = moved != start(0);
    for (unsigned i = 0; i < 3; ++i) kept = kept && std::abs(carried[i] - (box[i] + moved[i] - start(0)[i])) < .01f;
    check(kept, "the box keeps its place on the moving rock");
}

// A 118 box dropped on a falling piece rides its intact and "b" files: at the placement while
// intact, then the collision pose with n calcRPY rounds after n updates, and the last falling
// update's pose and rounds once fallen. The "c" file stays at the placement and carries nothing.
// Replayed or repeated clocks give the same frames as stepping through them.
void pieceSupports() {
    const auto kcl = floorKcl();
    // 60 updates intact, 60 shaking, 1 level, then 900 falling: fallen from timer 1021.
    const std::array<std::uint16_t, 8> settings{0, 1, 1, 1, 1, 1, 1, 0};
    const course::Position3 base{10000, 500, 10000};
    const course::FallingPiece piece(base, {0, 250, 0}, {1, 1, 1}, settings, {2, 0});
    course::CourseObjects objects;
    objects.pieces.push_back({piece, {kcl, {}, kcl}, 0});
    course::CoursePhysics physics(kcl, objects);
    const auto still = piece.placement();
    const course::CoursePhysics::SupportFrame placed{course::ObjectFrame::make(still.radians, still.position), 1};
    const float inf = std::numeric_limits<float>::infinity();
    const course::Position3 absent{inf, inf, inf};

    const auto drop = placed.toCourse({500, 50, 500});
    const auto hit = physics.sphere(drop, absent, 100, 0x6cebdfff);
    check(hit.support == std::size_t{0} && std::abs(hit.floorDepth - 50) < 1e-2f, "a box lands on the intact piece");
    const auto landed = physics.supportFrame(0);
    check(landed.frame.matrix == placed.frame.matrix, "the intact frame is the placement");
    const course::Position3 box = drop + course::Position3{0, 180, 0};

    course::PieceRotation expected(still.radians);
    const auto frameAt = [&](const course::ObjectClock& clock) {
        const auto pose = piece.collisionPose(clock.raceTimer);
        return course::ObjectFrame::make(expected.after(piece.collisionRounds(clock)), pose.position).matrix;
    };
    bool exact = true, steady = true;
    std::array<float, 12> fallen{};
    for (std::uint32_t update = 1; update <= 1400; ++update) {
        const course::ObjectClock clock{update + 100, std::int32_t(update)};
        physics.advance(clock);
        const auto matrix = physics.supportFrame(0).frame.matrix;
        exact = exact && matrix == frameAt(clock);
        if (update < 60) steady = steady && matrix == placed.frame.matrix;
        if (update == 1020) fallen = matrix;
        if (update > 1020) steady = steady && matrix == fallen;
        // A redraw or a second query on the same update changes nothing.
        physics.advance(clock);
        exact = exact && physics.supportFrame(0).frame.matrix == matrix;
    }
    check(exact, "the piece frame follows its collision pose and rounds");
    check(steady, "intact at the placement, fallen at the last falling pose");
    const auto carried = physics.supportFrame(0).toCourse(landed.toLocal(box));
    check(std::abs(carried[1] - (box[1] - 8990)) < .1f, "the box falls with the piece");
    check(std::hypot(carried[0] - box[0], carried[2] - box[2]) > 1, "the box turns with the drifting rotation");

    const auto onFallen = physics.sphere(drop, absent, 100, 0x6cebdfff);
    check(onFallen.floorDepth > 49 && !onFallen.support, "the fallen piece's \"c\" file carries nothing");

    // Jumping straight to a clock, or back to an earlier one, gives the stepped frame.
    course::CoursePhysics jumped(kcl, objects);
    jumped.advance({1300, 1200});
    check(jumped.supportFrame(0).frame.matrix == fallen, "a jump to a fallen clock");
    jumped.advance({190, 90});
    course::CoursePhysics fresh(kcl, objects);
    fresh.advance({190, 90});
    check(jumped.supportFrame(0).frame.matrix == fresh.supportFrame(0).frame.matrix &&
              fresh.supportFrame(0).frame.matrix != placed.frame.matrix,
          "a clock replayed backwards matches a fresh replay");

    // A hidden piece supports nothing.
    auto route = routeWith({object(508, presenceBits(1, 1, 1))});
    physics.setPresence(ObjectConditions(route, marked({"enable.cobj"}))
                            .presence(std::array<RaceStanding, 2>{onLap(2), onLap(1)}, 3, 0));
    physics.advance({1, 1});
    check(course::CourseQuery(physics, 0).sphere(drop, absent, 100, 0x6cebdfff).support == std::size_t{0} &&
              !course::CourseQuery(physics, 1).sphere(drop, absent, 100, 0x6cebdfff).support,
          "a hidden piece supports nothing for that racer");
}

// PlayerSub_updateMovingRoad's gates: a detached kart (route correction or bullet) only decays,
// and a powered one (Star, Mega or Thunder Cloud) keeps only the push along its drive direction.
void movingRoadGates() {
    course::FloorContacts floors;
    floors.add(true, course::Position3{3, 0, -4}, 0);
    const course::Position3 forward{0, 0, 1};
    course::Position3 eased{10, 0, 0};
    const auto decayed = course::updateMovingRoad(eased, floors, {.direction = forward, .detached = true});
    check(decayed == course::Position3{10 * .7f, 0, 0}, "detached decays on the ground");
    eased = {};
    const auto pushed = course::updateMovingRoad(eased, floors, {.direction = forward});
    check(std::abs(pushed[0] - .6f) < 1e-6f && std::abs(pushed[2] + .8f) < 1e-6f, "a free kart takes the whole push");
    eased = {};
    check(course::updateMovingRoad(eased, floors, {.direction = forward, .powered = true}) == course::Position3{},
          "powered drops a push against the drive direction");
    eased = {};
    const auto along = course::updateMovingRoad(eased, floors, {.direction = {0, 0, -1}, .powered = true});
    check(along[0] == 0 && std::abs(along[2] + .8f) < 1e-6f, "powered keeps a push along it");
}

// A fixed object's collision stays in its own frame at the KMP Y scale (ObjColManager), so the X and
// Z scales never stretch it and a degenerate Y scale leaves nothing to touch.
void fixedTransforms() {
    const auto kcl = floorKcl();
    const course::Position3 base{10000, 0, 10000};
    const auto physicsFor = [&](course::Position3 rotation, course::Position3 scale) {
        auto route = routeWith({object(535, 1)});
        route.objects[0].position = {base[0], base[1], base[2]};
        route.objects[0].rotation = {rotation[0], rotation[1], rotation[2]};
        route.objects[0].scale = {scale[0], scale[1], scale[2]};
        course::CourseAssets assets;
        assets.members["mdush.kcl"] = kcl;
        const auto objects = course::loadCourseObjects(assets, route, true);
        check(objects.fixed.size() == 1, "fixed object loaded");
        return course::CoursePhysics(floorKcl(), objects);
    };
    const auto at = [&](float x, float y, float z) { return course::Position3{base[0] + x, base[1] + y, base[2] + z}; };
    const auto near = [](float a, float b, float tolerance) { return std::abs(a - b) <= tolerance; };
    const auto drop = [](course::Position3 p) { return course::Position3{p[0], p[1] + 10, p[2]}; };

    // Half the Y scale halves the face in every direction: 2000 across, whatever X and Z say.
    {
        const auto physics = physicsFor({}, {3, 0.5f, 3});
        const auto inside = at(1000, 50, 200), beyond = at(2500, 50, 200);
        const auto hit = physics.sphere(inside, drop(inside), 100);
        check(near(hit.floorDepth, 50, 1e-3f) && near(hit.floorNormal[1], 1, 1e-6f), "Y scale shrinks the face");
        check(!physics.sphere(beyond, drop(beyond), 100), "X and Z scales do not stretch it");
    }
    // A quarter turn about Y carries local +X to course -Z (makeRT).
    {
        const auto physics = physicsFor({0, 90, 0}, {1, 1, 1});
        const auto turned = at(200, 50, -1000), unturned = at(1000, 50, 200);
        check(near(physics.sphere(turned, drop(turned), 100).floorDepth, 50, 1e-2f), "Y rotation places the face");
        check(!physics.sphere(unturned, drop(unturned), 100), "the unrotated face is gone");
    }
    // A tilt about X turns the floor normal to (0, cos, sin), and the query follows it.
    {
        const auto physics = physicsFor({30, 0, 0}, {1, 2, 1});
        const float c = std::cos(0.5235988f), s = std::sin(0.5235988f);
        // Local (500, 50, 300) at twice the size: a radius of 150 is 75 there, 25 into the face.
        const auto point = at(1000, 2 * (50 * c - 300 * s), 2 * (50 * s + 300 * c));
        const auto hit = physics.sphere(point, drop(point), 150);
        check(near(hit.floorDepth, 50, 1e-2f), "tilted depth");
        check(near(hit.floorNormal[0], 0, 1e-5f) && near(hit.floorNormal[1], c, 1e-4f) &&
                  near(hit.floorNormal[2], s, 1e-4f),
              "tilted normal");
    }
    // Only the Y scale is a divisor: a flat X scale keeps the face, a zero or negative Y scale has none.
    {
        const auto point = at(1000, 50, 200);
        check(physicsFor({}, {0, 1, 1}).sphere(point, drop(point), 100).floorDepth > 49, "zero X scale");
        for (const float y : {0.f, -1.f}) {
            const auto physics = physicsFor({}, {1, y, 1});
            for (const auto& p : {point, at(-1000, 50, -200), at(1000, -50, 200)})
                check(!physics.sphere(p, drop(p), 100) && !physics.sphere(p, p, 100), "degenerate Y scale");
        }
    }
}

// ColInfo +0x3C and +0x50 over the sources of one query: an object with its own collision offers
// its movement vector at its deepest floor (transformInfo), the roulette its own at 100, and the
// highest value wins. Walls offer nothing, and a racer's scope hides an object's vector with it.
void movementRecords() {
    const course::Position3 fixedAt{10000, 0, 10000}, dozerBase{20000, 0, 20000};
    auto route = routeWith({object(535, 1), object(504, 1), object(535, 1), object(518, 1), object(535, presenceBits(1, 1, 1))});
    route.objects[0].position = {fixedAt[0], fixedAt[1], fixedAt[2]};
    route.objects[1].position = {dozerBase[0], dozerBase[1], dozerBase[2]};
    route.objects[1].settings = {0, 1300, 480, 0, 240, 0, 0, 0};
    route.objects[2].position = {dozerBase[0] + 300, 20, dozerBase[2]};  // 20 above the machine's floor
    route.objects[3].position = {0, 30000, 0};
    route.objects[4].position = {-20000, 0, -20000};  // on the second lap only
    course::CourseAssets assets;
    assets.members["mdush.kcl"] = floorKcl();
    assets.members["mdush_1.kcl"] = floorKcl(12);  // the second 535, row 2, is a wall
    assets.members["bulldozer_left.kcl"] = floorKcl();
    assets.members["casino_roulette.kcl"] = floorKcl();
    assets.members["enable.cobj"] = {};
    const auto objects = course::loadCourseObjects(assets, route, true);
    course::CoursePhysics physics(floorKcl(), objects);
    const course::ObjectClock clock{400, 230};
    physics.advance(clock);
    const auto drop = [](course::Position3 p) { return course::Position3{p[0], p[1] + 10, p[2]}; };
    const auto at = [&](course::Position3 base, float x, float y, float z) {
        return course::Position3{base[0] + x, base[1] + y, base[2] + z};
    };

    const auto onFixed = at(fixedAt, 1000, 50, 200);
    const auto still = physics.sphere(onFixed, drop(onFixed), 100);
    check(still.movement && *still.movement == course::Position3{} && still.movementDepth == still.floorDepth,
          "a static object's floor keeps a zero vector at its depth");
    const course::Position3 onCourse{1000, 50, 200};
    check(!physics.sphere(onCourse, drop(onCourse), 100).movement, "course faces keep none");

    const auto dozer = course::MovingObject::make(504, dozerBase, {}, {1, 1, 1}, route.objects[1].settings)[0];
    const auto dozerAt = dozer.pose(clock).position;
    const auto onDozer = at(dozerAt, 100, 50, 200);
    const auto moving = physics.sphere(onDozer, drop(onDozer), 100);
    check(moving.movement && *moving.movement == dozer.movement(clock) && (*moving.movement)[0] != 0,
          "a bulldozer's floor carries its step");

    // The wall copy 20 above the machine adds a wall contact but no vector, so the machine's stays.
    const auto underWall = at(dozerAt, 450, 50, 200);
    const auto walled = physics.sphere(underWall, drop(underWall), 100);
    check((walled.types & 1u << 12) && walled.movement && *walled.movement == dozer.movement(clock),
          "a wall offers no vector");

    const course::Position3 onRoulette{1000, 30000 + 50, 200};
    const auto turning = physics.sphere(onRoulette, drop(onRoulette), 100);
    const auto roulette = course::MovingObject::make(518, {0, 30000, 0}, {}, {1, 1, 1}, {})[0];
    check(turning.movement && *turning.movement == roulette.turnMovement(onRoulette) && turning.movementDepth == 100,
          "the roulette's own vector at 100 beats a shallower floor");
    const auto deep = physics.sphere(onRoulette, drop(onRoulette), 300);
    check(deep.movement && *deep.movement == course::Position3{} && deep.floorDepth > 100,
          "a floor deeper than 100 keeps the collision's zero vector");

    const ObjectConditions rules(route, assets.members);
    const std::array<RaceStanding, 2> standings{onLap(2), onLap(1)};
    physics.setPresence(rules.presence(standings, 3, 0));
    const auto hidden = at({-20000, 0, -20000}, 1000, 50, 200);
    check(course::CourseQuery(physics, 0).sphere(hidden, drop(hidden), 100).movement &&
              !course::CourseQuery(physics, 1).sphere(hidden, drop(hidden), 100).movement,
          "a hidden object keeps no vector for that racer");
}

// Water level objects (GOBJ 2 ObjPsea, 4 venice_nami): only rows present for one player count
// load, the last of them is the water, and the level follows each object update. enable.cobj
// conditions leave it alone.
void seaObjects() {
    const auto kcl = floorKcl();
    course::CourseAssets assets;
    const auto load = [&](std::vector<race::CourseObject> objects) {
        return course::CoursePhysics(kcl, course::loadCourseObjects(assets, routeWith(std::move(objects))));
    };
    check(!load({object(537, 1)}).seaLevel(), "no water without a level object");

    auto psea = object(course::SeaLevel::pseaId, 1);
    psea.position = {0, -5700, 0};
    auto nami = object(course::SeaLevel::namiId, presenceBits(1, 1, 1));
    nami.position = {0, 2000, 0};
    // A rise of 1 per update to 400, held 400, to 1200, held 400, then to 2400.
    nami.settings = {100, 2400, 400, 400, 1200, 400, 0, 0};
    auto absent = psea;
    absent.presence = 0x3e;  // every count but one player
    check(!load({absent}).seaLevel(), "a level object absent for one player is no water");

    auto sea = load({psea, nami, absent});
    sea.advance({1, 0});
    check(sea.seaLevel() == 2000, "the last present level object wins, at its placement before the timer");
    const std::array<std::pair<std::int32_t, float>, 10> ramp{
        {{400, 400}, {800, 400}, {1200, 800}, {1600, 1200}, {2000, 1200}, {2400, 1600}, {3200, 2400}, {4000, 2400},
         {0, 0}, {20000, 2400}}};
    for (const auto& [timer, rise] : ramp) {
        sea.advance({std::uint32_t(timer) + 500, timer});
        check(sea.seaLevel() == 2000 + rise, "the ramp at race timer " + std::to_string(timer));
    }
    sea.advance({600, 100});
    check(std::abs(*sea.seaLevel() - (2000 + 100 + 80)) < .01f, "the wave crests a quarter period in");
    sea.advance({900, 300});
    check(std::abs(*sea.seaLevel() - (2000 + 300 - 80)) < .01f, "and troughs three quarters in");

    // Gallant Grotto's settings: 7 per hundred updates truncates the first rise to 714 updates,
    // which end 0.02 short of the hold's 50.
    auto grotto = nami;
    grotto.settings = {7, 700, 50, 400, 500, 600, 20, 0};
    auto steps = load({grotto});
    const auto namiWave = [](std::int32_t timer) {
        const float turn = 3.14159265358979f * float(2 * (timer % 400)) / 400;
        return 80 * course::trig::sinIndex(course::trig::indexPerRadian * turn);
    };
    steps.advance({1, 713});
    check(steps.seaLevel() == (2000 + float(713) * .07f) + namiWave(713), "the first rise until update 714");
    steps.advance({1, 714});
    check(steps.seaLevel() == (2000.f + 50) + namiWave(714), "the hold starts at the first level");

    auto still = nami;
    still.settings = {0, 700, 50, 400, 500, 600, 20, 0};  // a zero rate never leaves the start
    auto stuck = load({still});
    stuck.advance({1, 4000});
    check(stuck.seaLevel() == 2000, "a zero rate keeps the placement height");
    still.settings = {};
    auto empty = load({still});
    empty.advance({1, 4000});
    check(empty.seaLevel() == 2000, "all zero settings stay at the placement height");

    auto wave = load({nami, psea});
    const float center = 9590.3994140625f + ((-5700.f + 648.f) + 1.f);
    wave.advance({0, 0});
    check(wave.seaLevel() == center, "ObjPsea before its first update");
    wave.advance({1, 0});
    check(wave.seaLevel() == center, "ObjPsea's first update reads counter zero");
    wave.advance({1203, 900});
    check(wave.seaLevel() == center, "its counter repeats every 1202 updates, whatever the race timer");
    wave.advance({1202, 0});
    const float last = *wave.seaLevel();
    check(last > center && last < center + 1, "counter 1201 is just past a full turn of 1200");
    wave.advance({301, 0});
    check(std::abs(*wave.seaLevel() - (center + 140)) < .01f, "a quarter turn crests 140 above the center");

    // enable.cobj hides a conditional row from collision, not the water.
    assets.members["enable.cobj"] = {};
    auto conditional = load({nami});
    const ObjectConditions rules(routeWith({nami}), assets.members);
    const std::array<RaceStanding, 1> lapThree{onLap(3)};
    const auto hidden = rules.presence(lapThree, 1, 0);
    check(!hidden.collides(0, 0), "the row's condition hides it on lap 3");
    conditional.setPresence(hidden);
    conditional.advance({1, 400});
    check(conditional.seaLevel() == 2400, "a hidden conditional level object stays the water");
}

}  // namespace

int main() {
    markers();
    lapModes();
    checkpointModes();
    progressModes();
    presence();
    paths();
    resources();
    queries();
    supports();
    pieceSupports();
    movingRoadGates();
    fixedTransforms();
    movementRecords();
    seaObjects();
    if (failures) {
        std::cerr << failures << " failed\n";
        return 1;
    }
    std::cout << "course extensions: all checks passed\n";
    return 0;
}
