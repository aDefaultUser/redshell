// check_cpu_route [FILES]: the CPU route start, the type 18 route trigger with AREA type 4, the
// blocked-route counters and correction phases, and the item handler's route inputs on synthetic
// routes, without course files. Given the extracted disc's files directory, also kart bumps
// between two real karts driving on a synthetic floor, through Driver::advanceAll into the CPU offsets.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <filesystem>
#include <initializer_list>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "archive.hpp"
#include "cpu_field.hpp"
#include "driver.hpp"

namespace {
using namespace native;
using race::CpuField;

int failures = 0;
void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        std::cerr << "FAIL " << what << "\n";
    }
}

constexpr unsigned pointCount = 10;
constexpr unsigned launch = CpuField::launchTick, driving = CpuField::firstInputTick;

// Ten points 2000 apart along +x in one looping group. Boxes of half width 5000 behind the
// route, far from every target: AREA type 4 with enemy points 5, 8, 255 (none) and 200 (past the
// list), and a camera area that is not type 4.
race::CourseRoute course() {
    race::CourseRoute route;
    for (unsigned i = 0; i < pointCount; ++i) route.enemyPoints.push_back({{2000.f * i, 0, 0}, 1, 0, 0, 0});
    race::RouteGroup group{0, std::uint8_t(pointCount), {}, {}, 0};
    group.previous.fill(255), group.next.fill(255);
    group.previous[0] = group.next[0] = 0;
    route.enemyGroups.push_back(group);
    // A grid start whose nearest enemy point is 6. The CPUs must still start at point 0.
    route.starts.push_back({{12000, 0, 0}, {0, 0, 0}, -1, 6});
    auto area = [&](float z, std::uint8_t type, std::uint8_t point) {
        route.areas.push_back({0, type, 0, 0, {-20000, 0, z}, {0, 0, 0}, {1, 1, 1}, 0, 0, 255, point});
    };
    area(0, 4, 5);
    area(20000, 4, 8);
    area(40000, 4, 255);
    area(60000, 4, 200);
    area(80000, 0, 3);
    return route;
}

constexpr race::Vec3 areaFive{-20000, 100, 0}, areaEight{-20000, 100, 20000}, areaNone{-20000, 100, 40000},
    areaPast{-20000, 100, 60000}, otherType{-20000, 100, 80000}, outside{-20000, 100, -40000};

// Points 0 to 5 along +x in group A, which branches to point 6 (group B) or point 7 (group C,
// ENPT setting1 1, a shortcut candidate), both back to A. Point 2 has setting3 0x80 (a mushroom
// countdown pause) and point 3 setting1 2 (an early mushroom use).
race::CourseRoute branchCourse() {
    race::CourseRoute route;
    for (unsigned i = 0; i < 6; ++i)
        route.enemyPoints.push_back({{2000.f * i, 0, 0}, 1, std::uint16_t(i == 3 ? 2 : 0), 0, std::uint8_t(i == 2 ? 0x80 : 0)});
    route.enemyPoints.push_back({{12000, 0, 2000}, 1, 0, 0, 0});
    route.enemyPoints.push_back({{12000, 0, -2000}, 1, 1, 0, 0});
    auto group = [&](std::uint8_t start, std::uint8_t count, std::initializer_list<std::uint8_t> next,
                     std::initializer_list<std::uint8_t> previous) {
        race::RouteGroup g{start, count, {}, {}, 0};
        g.previous.fill(255), g.next.fill(255);
        std::copy(next.begin(), next.end(), g.next.begin());
        std::copy(previous.begin(), previous.end(), g.previous.begin());
        route.enemyGroups.push_back(g);
    };
    group(0, 6, {1, 2}, {1, 2});
    group(6, 1, {0}, {0});
    group(7, 1, {0}, {0});
    route.starts.push_back({{0, 0, 0}, {0, 0, 0}, -1, 0});
    return route;
}

struct Field {
    race::CourseRoute route;
    course::CourseAssets assets{};
    race::Selection selection{.engineClass = 2};
    rider::Grid grid{};
    std::optional<CpuField> cpus;
    race::RaceFrame previous{};
    std::array<course::DriverInput, CpuField::count> inputs{};
    std::array<race::cpu::ItemHolderView, 12> holders{};  // by racer

    explicit Field(race::CourseRoute chosen = course()) : route(std::move(chosen)) {
        for (unsigned i = 0; i < grid.size(); ++i) grid[i] = {0, 0, 0, i};
        cpus.emplace(route, assets, selection, grid, false);
        for (unsigned i = 0; i < previous.racers.size(); ++i) {
            previous.racers[i].place = i + 1;
            previous.racers[i].state.position = {-20000, 100, -40000};
        }
    }
    // Opponent 0 (racer 1) at position, with or without the type 18 trigger.
    void step(unsigned tick, race::Vec3 position, bool trigger) {
        auto& racer = previous.racers[1].state;
        racer.position = {position.x, position.y, position.z};
        racer.routeTrigger = trigger;
        cpus->advance(previous, tick, inputs, holders);
    }
    // Opponent 0 on its route target, so every update advances a point.
    void drive(unsigned tick) {
        const auto target = route0().target;
        step(tick, {target.x, target.y, target.z}, false);
    }
    const CpuField::Route& route0() const { return cpus->opponent(0).route; }
    std::uint64_t stream() { return cpus->random().state; }
};

bool at(const CpuField::Route& r, unsigned point) {
    return r.previous == point && r.current == point && r.earlier[0] == point && r.earlier[1] == point &&
           r.next == (point + 1) % pointCount;
}

void start() {
    Field f;
    bool zero = true;
    for (unsigned i = 0; i < CpuField::count; ++i) {
        const auto& r = f.cpus->opponent(i).route;
        zero = zero && r.previous == 0 && r.current == 0 && r.next == 1;
    }
    check(zero, "every CPU starts at enemy point 0, not the grid's nearest point");
}

// On the launch update no decision or item draws, so the trigger's draws stand alone.
void redirect() {
    Field a, b;
    a.step(launch, areaFive, true);
    b.step(launch, areaFive, false);
    const auto& r = a.route0();
    check(at(r, 5), "a type 18 contact in AREA 4 moves every route point to its enemy point");
    check(r.mode == 2 && r.radius == 1000 && r.corner == 0 && r.previousCorner == 0, "the reset path state");
    check(r.limit == 50 && r.offset >= -50 && r.offset <= 50, "the offset within the new point's width");
    auto twin = b.cpus->random();
    twin.next();
    check(a.stream() == twin.state, "the reset draws only the lateral offset with one follower");
    check(b.route0().current == 0, "no trigger, no reset");

    // Still in contact: latched, even inside another area.
    a.step(launch + 1, areaEight, true);
    check(at(a.route0(), 5), "a held contact does not redirect again");
    // A tick without contact rearms it.
    a.step(launch + 2, areaEight, false);
    a.step(launch + 3, areaEight, true);
    check(at(a.route0(), 8), "the next contact after a release redirects");
}

void latchWithoutArea() {
    Field f;
    f.step(launch, outside, true);
    f.step(launch + 1, areaFive, true);
    check(f.route0().current == 0, "a contact outside AREA 4 still latches");
    f.step(launch + 2, areaFive, false);
    f.step(launch + 3, areaFive, true);
    check(at(f.route0(), 5), "and rearms after a release");

    Field g;
    g.step(launch, otherType, true);
    check(g.route0().current == 0, "only AREA type 4 redirects");
}

void invalidPoint() {
    for (const auto position : {areaNone, areaPast}) {
        Field a, b;
        a.step(launch, position, true);
        b.step(launch, position, false);
        check(a.route0().current == 0 && a.route0().next == 1, "an invalid enemy point keeps the route");
        check(a.stream() == b.stream(), "an invalid enemy point draws nothing");
    }
}

void respawnRearms() {
    Field f;
    f.step(launch, areaFive, true);
    f.cpus->respawn(0, {{0, 0, 0}, {0, 0, 0}, 0, -1, 2, 0}, {0, 0, 0});
    check(at(f.route0(), 2), "a respawn resets the route at the marker's point");
    f.step(launch + 1, areaEight, true);
    check(at(f.route0(), 8), "a respawn rearms the trigger");

    Field g;
    const auto before = g.stream();
    g.cpus->respawn(0, {{0, 0, 0}, {0, 0, 0}, 0, -1, 255, 0}, {0, 0, 0});
    check(g.route0().current == 0 && g.stream() == before, "a marker without an enemy point keeps the route");
}

// A stationary kart counts slow updates, samples and updates since a point. A damage reaction
// pauses all three, a respawn holds the first two and counts the third.
void blockedCounters() {
    auto run = [](bool damaged, bool respawning) {
        Field f;
        auto& pose = f.previous.racers[1];
        pose.damaged = damaged;
        pose.respawning = respawning;
        for (unsigned tick = launch; tick < driving + 80; ++tick) f.step(tick, outside, false);
        return f.cpus->opponent(0).correction;
    };
    const auto normal = run(false, false), damaged = run(true, false), lowered = run(false, true);
    check(normal.slow > 0 && normal.shortSamples > 0 && normal.sincePoint > 0, "a blocked kart counts");
    check(damaged.slow == 0 && damaged.age == 0 && damaged.shortSamples == 0 && damaged.sincePoint == 0,
          "a damage reaction pauses the blocked counts");
    check(lowered.slow == 0 && lowered.age == 0 && lowered.shortSamples == 0 && lowered.sincePoint == normal.sincePoint,
          "a respawn holds the slow count and samples and counts updates since a point");
}

// Opponent 0 drives to the branch after point 5 with or without a mushroom. Mode 2 (engine class
// 2) sets the shortcut flag on the mushroom entry, the second driving update; the branch is chosen
// when point 5 becomes the next point, on the fifth advance. Inactive items keep the mushroom.
unsigned branchAfterFive(bool mushroom) {
    Field f(branchCourse());
    if (mushroom) f.holders[1] = {.held = race::Item::mushroom, .usable = false};
    unsigned tick = launch;
    while (f.route0().next < 6 && tick < launch + 10) f.drive(tick++);
    return f.route0().next;
}

void shortcutBranch() {
    check(branchAfterFive(false) == 6, "without the flag the route avoids the setting1 1 point");
    check(branchAfterFive(true) == 7, "the shortcut flag picks the setting1 1 point");
}

// The descriptor follows each normal switch from the point left; a forced reset clears it.
void descriptor() {
    Field f(branchCourse());
    f.holders[1] = {.held = race::Item::mushroom, .usable = false};
    bool paused = false, early = false;
    // Four advances: points 1, 2, 3 and 4 in turn.
    for (unsigned tick = launch; tick < launch + 4; ++tick) {
        f.drive(tick);
        const auto& r = f.route0();
        if (r.current == 3) paused = r.switched && r.leftSetting3 == 0x80 && r.leftSetting1 == 0;
        if (r.current == 4) early = r.switched && r.leftSetting1 == 2 && r.leftSetting3 == 0;
    }
    check(paused, "leaving point 2 sets the descriptor's setting3");
    check(early, "leaving point 3 sets the descriptor's setting1");
    check(f.cpus->opponent(0).items.shortcut(), "the mushroom entry set the flag");
    // The forced reset at point 5, just after leaving point 3, still sees the flag: the item handler's idle request applies on
    // its next update, whose state change clears the flag, and the entry after it sets it again.
    f.cpus->respawn(0, {{0, 0, 0}, {0, 0, 0}, 0, -1, 5, 0}, {0, 0, 0});
    const auto& r = f.route0();
    check(r.current == 5 && r.next == 7 && r.leftSetting1 == 0 && r.leftSetting3 == 0,
          "a forced reset clears the descriptor and chooses with the flag");
    check(f.cpus->opponent(0).items.shortcut(), "the respawn keeps the flag until the next update");
    f.step(launch + 4, outside, false);
    check(!f.cpus->opponent(0).items.shortcut(), "the next update leaves the mushroom state");
    f.step(launch + 5, outside, false);
    check(f.cpus->opponent(0).items.shortcut(), "and enters it again");
}

// Only the rank manager's front group may hold a green shell, whatever the live place.
void frontGroup() {
    Field f;
    for (unsigned i = 0; i < f.previous.racers.size(); ++i) f.previous.racers[i].place = 12 - i;
    for (auto& holder : f.holders) holder.held = race::Item::greenShell;
    f.step(launch, outside, false);
    f.step(driving, outside, false);
    unsigned front = 0, held = 0;
    bool onlyFront = true;
    for (unsigned i = 0; i < CpuField::count; ++i) {
        const bool member = f.cpus->ranks().entry(i).group == 0;
        front += member;
        if (f.cpus->opponent(i).item.press) {
            ++held;
            onlyFront = onlyFront && member && f.previous.racers[i + 1].place > 3;
        }
    }
    check(front == 3 && held > 0 && onlyFront, "front-group CPUs hold, at the back of the live order");
}

// A blocked kart starts the correction; no item decision is made while it lasts.
void correctionGate() {
    Field f;
    f.holders[1].held = race::Item::banana;
    unsigned correcting = 0, pressed = 0, pressedCorrecting = 0;
    for (unsigned tick = launch; tick < driving + 400; ++tick) {
        f.step(tick, outside, false);
        const auto& opponent = f.cpus->opponent(0);
        correcting += opponent.correction.active;
        pressed += opponent.item.press;
        pressedCorrecting += opponent.correction.active && opponent.item.press;
    }
    check(correcting > 0 && pressedCorrecting == 0, "no item use during a correction");
    check(pressed > 0, "the banana is used outside it");
}

// A damaged kart skips the trick chance before its draw.
void damagedTrick() {
    race::cpu::Control control;
    race::cpu::Random random{7};
    race::cpu::Actions row{};
    row.fill(100);
    control.requestTrick({.airStart = true, .damaged = true}, row, false, random);
    check(random.state == 7, "no trick draw while damaged");
    control.requestTrick({.airStart = true}, row, false, random);
    check(random.state != 7, "the trick chance draws otherwise");
}

// A stopped kart's blocked correction, through a wall in phase 1 or 2. The wall returns it to
// phase 0, whose timer and amount first step on the next update (0x807451D8).
void wallPhase() {
    for (const bool second : {false, true}) {
        Field f;
        auto& state = f.previous.racers[1].state;
        const auto& c = f.cpus->opponent(0).correction;
        unsigned tick = launch;
        while (!c.active && tick < driving + 200) f.step(tick++, outside, false);
        check(c.active && c.phase == 1 && c.timer == 1 && c.amount == 0, "a blocked kart starts its correction");
        if (second) {
            // Within 300 of the target across, above it and behind it along the route, so no
            // point is reached.
            const auto target = f.inputs[0].cpu->target.value();
            f.step(tick++, {target[0] - 100, target[1] + 1000, target[2]}, false);
            check(c.active && c.phase == 2 && c.timer == 1, "near its target the correction reaches phase 2");
        }
        const auto phase = second ? "phase 2" : "phase 1";
        state.wallContact = true;
        f.step(tick++, outside, false);
        check(c.active && c.phase == 0 && c.timer == 1 && c.amount == 0,
              std::string("a wall in ") + phase + " returns to phase 0 without its step");
        state.wallContact = false;
        f.step(tick++, outside, false);
        check(c.active && c.phase == 0 && c.timer == 2 && std::abs(c.amount - 0.01f) < 1e-6f,
              std::string("after a wall in ") + phase + ", phase 0 steps on the next update and holds");
    }
}

// A synthetic floor, as in check_rescue and check_battle.
using Bytes = std::vector<std::uint8_t>;
using course::Driver;
using course::Position3;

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

// One upward triangle (0,y,0), (7000,y,0), (0,y,7000) in a single 8192 cell from -1000.
Bytes floorKcl(float y) {
    constexpr float size = 7000;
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
    w.f32(prisms, size * s);
    w.u16(prisms + 4, 0), w.u16(prisms + 6, 0), w.u16(prisms + 8, 1), w.u16(prisms + 10, 2), w.u16(prisms + 12, 3);
    w.u16(prisms + 14, 0);
    w.u32(tree, 0x80000004u);
    w.u16(tree + 6, 1), w.u16(tree + 8, 0);
    b.resize(tree + 16);
    return b;
}

// Ten points 2000 apart along +x, ahead of and far from the floor so the karts reach none,
// and wide enough (limit 1000) that a bump from the centre stays inside it.
race::CourseRoute wideCourse() {
    auto route = course();
    for (auto& point : route.enemyPoints) point.position.x += 20000, point.position.z = 100000, point.scale = 20;
    route.areas.clear();
    return route;
}

constexpr float floorY = 1000;

// Vehicle 14 with driver row 4 in 150cc, from the disc.
struct Kart {
    explicit Kart(const std::filesystem::path& files) : common(loadArchive(files / "Race/Common.szs")) {}
    static constexpr unsigned vehicle = 14;
    Archive common;
    course::KartGeometry geometry{common.at(std::string(course::vehicleBsp(vehicle))),
                                  common.at("bikePartsDispParam.bin"), vehicle, common.at("kartParam.bin")};
    course::DriverStats stats{common.at("kartParam.bin"), common.at("driverParam.bin"), vehicle, 4, {}};
};

// Two real drivers on the floor feeding opponents 0 and 1 (racers 1 and 2) of a CPU field. They
// start 600 apart across a yaw of 30, the second on the first one's right (pose +X, right = 1)
// or left (-1), on headings that cross at twice apart degrees.
struct Bumps {
    Bytes kcl = floorKcl(floorY);
    course::CoursePhysics physics{kcl};
    std::vector<Driver> pair;
    std::vector<race::KartContact> contacts;
    Field field{wideCourse()};
    unsigned tick = launch;

    Bumps(const Kart& kart, float right, float apart) {
        constexpr float yaw = 30, radians = yaw * 3.14159265f / 180;
        const Position3 first{800, floorY + 60, 800};
        const Position3 second{first[0] + 600 * right * std::cos(radians), first[1],
                               first[2] - 600 * right * std::sin(radians)};
        pair.emplace_back(physics, kart.geometry, kart.stats, first, Position3{0, yaw + apart * right, 0}, 0);
        pair.emplace_back(physics, kart.geometry, kart.stats, second, Position3{0, yaw - apart * right, 0}, 1);
        // Settle each on the floor alone, then drive to the first contact.
        for (unsigned u = 0; u < 30; ++u)
            for (auto& driver : pair) driver.advance({});
        while (contacts.empty() && tick < launch + 400) step();
    }
    // One kart update of both at full throttle, then the next CPU update reads its frame from the
    // centre of the path.
    void step() {
        std::array<course::DriverInput, 2> inputs{};
        for (auto& input : inputs) input = {.accelerate = true, .racing = true};
        std::array<Driver*, 2> pointers{&pair[0], &pair[1]};
        contacts.clear();
        Driver::advanceAll(pointers, inputs, &contacts);
        for (unsigned i = 0; i < 2; ++i) {
            field.cpus->addOffset(i, -field.cpus->opponent(i).route.offset);
            field.previous.racers[i + 1].state = pair[i].state();
        }
        field.cpus->advance(field.previous, tick++, field.inputs);
    }
    float offset(unsigned i) const { return field.cpus->opponent(i).route.offset; }
    float lateral(unsigned i) const { return pair[i].state().bumpLateral; }
    // The kart's pose column 0 against the way to the other kart.
    float side(unsigned i) const {
        const auto& pose = pair[i].pose();
        const auto& self = pair[i].state().position;
        const auto& other = pair[1 - i].state().position;
        float sum = 0;
        for (unsigned k = 0; k < 3; ++k) sum += pose[4 * k] * (other[k] - self[k]);
        return sum;
    }
    // Neither kart took a bump on the last update, and each CPU offset stayed at the centre.
    bool quiet() const {
        bool none = contacts.empty();
        for (unsigned i = 0; i < 2; ++i) none = none && !pair[i].state().bumped && lateral(i) == 0 && offset(i) == 0;
        return none;
    }
};

// 0x8073D1F0, away from the lateral push: 500 to 650 between projections 5 and 15.
float expectedShift(float lateral) {
    const float size = std::clamp(std::abs(lateral), 5.f, 15.f);
    return (lateral > 0 ? -1.f : 1.f) * (500 + (size - 5) * 15);
}

// A bump both karts took on the last update: the higher index first, each pushed along its own
// lateral axis away from the other by at least the stopped push of 3, and each CPU offset moved
// by the lateral band.
bool checkBump(const Bumps& b, float right, const std::string& what) {
    const bool both = b.contacts.size() == 2 && b.contacts[0].receiver == 1 && b.contacts[1].receiver == 0;
    check(both, what + ": both karts take it, the higher index first");
    if (!both) return false;
    check(b.side(0) * right > 0 && b.side(1) * right < 0, what + ": on the expected sides");
    for (unsigned i = 0; i < 2; ++i) {
        const auto name = what + ", kart " + std::to_string(i);
        check(b.pair[i].state().bumped, name + " is bumped");
        check(b.lateral(i) * b.side(i) < 0, name + " is pushed away from the other");
        check(std::abs(b.lateral(i)) > 2.9f && std::abs(b.lateral(i)) <= 100,
              name + " is pushed along its lateral axis");
        check(b.offset(i) == expectedShift(b.lateral(i)), name + ": the CPU offset moves by the lateral band");
    }
    return true;
}

// At speed on headings 12 degrees apart the push lands inside the band, where a forward
// projection would see almost nothing. At matched speeds the second push reads the first
// recipient's cut speed. The flags clear on the next update and the offsets move once.
void drivingBumps(const Kart& kart) {
    for (const float right : {1.f, -1.f}) {
        Bumps b(kart, right, 6);
        const auto what = std::string("bump at speed, second on the ") + (right > 0 ? "right" : "left");
        if (!checkBump(b, right, what)) continue;
        check(std::abs(b.lateral(0)) > 5 && std::abs(b.lateral(1)) > 5 &&
                  std::min(std::abs(b.lateral(0)), std::abs(b.lateral(1))) < 15,
              what + ": the push lands inside the 5 to 15 band");
        check(std::abs(b.lateral(0)) < std::abs(b.lateral(1)), what + ": the lower index takes the smaller push");
        b.step();
        check(b.quiet(), what + ": the next update clears the bump and leaves the offsets");
    }
}

// On headings 80 degrees apart the karts keep pressing together. The cooldown turns the bumps of
// the next nine updates away with no stale flag or offset, and the tenth bumps again.
void cooldownBumps(const Kart& kart) {
    for (const float right : {1.f, -1.f}) {
        Bumps b(kart, right, 40);
        const auto what = std::string("pressing bump, second on the ") + (right > 0 ? "right" : "left");
        if (!checkBump(b, right, what)) continue;
        bool quiet = true;
        for (unsigned u = 1; u < 10; ++u) {
            b.step();
            quiet = quiet && b.quiet();
        }
        check(quiet, what + ": no bump, flag or offset through the cooldown");
        b.step();
        checkBump(b, right, what + " after the cooldown");
    }
}
}  // namespace

int main(int argc, char** argv) {
    start();
    redirect();
    latchWithoutArea();
    invalidPoint();
    respawnRearms();
    blockedCounters();
    damagedTrick();
    wallPhase();
    shortcutBranch();
    descriptor();
    frontGroup();
    correctionGate();
    if (argc >= 2) {
        const Kart kart(argv[1]);
        drivingBumps(kart);
        cooldownBumps(kart);
    }
    if (failures) {
        std::cerr << failures << " CPU route check(s) failed\n";
        return 1;
    }
    std::cout << "CPU route checks passed\n";
}
