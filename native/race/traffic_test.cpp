// Portable checks of course traffic on synthetic routes and tables: rail motion, speed
// changes, turning and cyclic routes, smooth routes, zero chords, poses, invalid placements,
// mode rules, the broad search of bomb cars and trucks, the hull margin, contacts, presence,
// immunity, side swipe knocks, star knocks and bomb blasts.

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "course_extensions.hpp"
#include "race_items.hpp"
#include "traffic.hpp"

namespace {

using namespace native::race;

int failures = 0;
void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        std::fprintf(stderr, "FAIL %s\n", what.c_str());
    }
}
bool near(float a, float b, float tolerance = .01f) { return std::abs(a - b) <= tolerance; }
bool finite(Vec3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

struct Writer {
    std::vector<std::uint8_t>& b;
    void u32(std::size_t at, std::uint32_t v) {
        for (unsigned i = 0; i < 4; ++i) b[at + i] = std::uint8_t(v >> (24 - 8 * i));
    }
    void u16(std::size_t at, std::uint16_t v) { b[at] = std::uint8_t(v >> 8), b[at + 1] = std::uint8_t(v); }
    void f32(std::size_t at, float v) { u32(at, std::bit_cast<std::uint32_t>(v)); }
    void vec(std::size_t at, native::course::Position3 v) {
        for (unsigned i = 0; i < 3; ++i) f32(at + 4 * i, v[i]);
    }
};

// A synthetic vehicle whose enabled sphere reaches 60 + 80 = 140 along Y and less along Z. The
// larger disabled sphere does not count, so the kart radius is 140 and its broad search reach
// against a truck is 1100 + 25 + 140 = 1265.
constexpr float kartRadius = 140;
std::vector<std::uint8_t> vehicleBsp() {
    std::vector<std::uint8_t> b(0x25c);
    Writer w{b};
    auto sphere = [&](unsigned slot, bool enabled, native::course::Position3 center, float radius) {
        const std::size_t at = 4 + 24 * slot;
        w.u16(at, enabled), w.vec(at + 4, center), w.f32(at + 16, radius);
    };
    sphere(0, true, {0, 60, 20}, 80);
    sphere(1, false, {0, 100, 0}, 200);
    for (unsigned axle = 0; axle < 2; ++axle) {
        const std::size_t at = 0x1a4 + axle * 0x2c;
        w.u16(at, 1);
        w.f32(at + 4, 1000), w.f32(at + 8, 100), w.f32(at + 12, 40);
        w.vec(at + 16, {60, 0, axle ? -80.f : 80.f});
        w.f32(at + 32, 15), w.f32(at + 36, 15);
    }
    return b;
}

ObjectRoute line(unsigned points, float spacing, bool cyclic, bool smooth = false) {
    ObjectRoute route{smooth, cyclic, {}};
    for (unsigned i = 0; i < points; ++i) route.points.push_back({{0, 0, float(i) * spacing}, 0, 0});
    return route;
}

// ObjFlow.bin with the three traffic rows and their dummies: id, class name, collision kind at
// +0x6a and sizes after it.
std::vector<std::uint8_t> flow() {
    struct Row {
        std::uint16_t id;
        const char* name;
        std::uint16_t kind, x, y, z;
    };
    const Row rows[] = {{208, "kart_truck", 3, 210, 300, 500}, {209, "car_body", 3, 180, 240, 375},
                        {222, "K_bomb_car", 1, 100, 0, 0},     {223, "K_bomb_car_dummy", 1, 100, 0, 0},
                        {224, "car_body_dummy", 3, 180, 240, 375}, {225, "kart_truck_dummy", 3, 210, 300, 500}};
    std::vector<std::uint8_t> data{0, std::uint8_t(std::size(rows))};
    for (const auto& r : rows) {
        std::vector<std::uint8_t> row(0x74);
        const auto put = [&](std::size_t at, std::uint16_t v) { row[at] = std::uint8_t(v >> 8), row[at + 1] = std::uint8_t(v); };
        put(0, r.id);
        for (std::size_t i = 0; r.name[i]; ++i) row[2 + i] = std::uint8_t(r.name[i]);
        put(0x6a, r.kind), put(0x6c, r.x), put(0x6e, r.y), put(0x70, r.z);
        data.insert(data.end(), row.begin(), row.end());
    }
    return data;
}

// GeoHitTable with one row per id and four kart columns (normal, star, mega, bullet).
std::vector<std::uint8_t> table(bool kartObj) {
    struct Row {
        std::uint16_t id;
        std::array<std::uint16_t, 4> kart, object;
    };
    const Row rows[] = {{208, {30, 0, 8, 0}, {0, 5, 0, 5}}, {209, {30, 0, 0, 0}, {0, 5, 5, 5}},
                        {222, {32, 0, 0, 0}, {5, 5, 5, 5}}, {223, {32, 0, 0, 0}, {5, 5, 5, 5}},
                        {224, {0, 0, 0, 0}, {0, 0, 0, 0}},  {225, {0, 0, 0, 0}, {0, 0, 0, 0}}};
    std::vector<std::uint8_t> data{0, std::uint8_t(std::size(rows)), 0, 4};
    const auto put = [&](std::uint16_t v) { data.push_back(std::uint8_t(v >> 8)), data.push_back(std::uint8_t(v)); };
    for (const auto& r : rows) {
        put(r.id);
        for (const auto v : kartObj ? r.object : r.kart) put(v);
    }
    std::vector<std::int16_t> map(230, -1);
    for (unsigned i = 0; i < std::size(rows); ++i) map[rows[i].id] = std::int16_t(i);
    for (const auto v : map) put(std::uint16_t(v));
    return data;
}

CourseObject vehicle(std::uint16_t id, std::uint16_t route, std::uint16_t point, std::uint16_t slow, std::uint16_t fast,
                     std::uint16_t variant = 0, Vec3 scale = {1, 1, 1}) {
    CourseObject object{};
    object.id = id;
    object.route = route;
    object.scale = scale;
    object.settings = {point, slow, fast, variant, 0, 0, 0, 0};
    object.presence = 63;
    return object;
}

// A kart facing +z with its origin at a point, as an object check sees it.
TrafficRacer kart(Vec3 at, unsigned column = 0, float scale = 1) {
    TrafficRacer racer;
    racer.pose = {1, 0, 0, at.x, 0, 1, 0, at.y, 0, 0, 1, at.z};
    racer.position = at;
    racer.vehicle = 1;
    racer.scale = scale;
    racer.radius = kartRadius;
    racer.column = column;
    racer.active = true;
    return racer;
}

constexpr TrafficRules managed{false, true};

void vehicleGeometry() {
    const native::course::KartGeometry geometry(vehicleBsp());
    check(geometry.radius == kartRadius, "KartGeometry radius of the synthetic BSP, got " + std::to_string(geometry.radius));
}

void linearRail() {
    auto route = line(5, 1000, false);
    RailFollower rail(route, 0);
    rail.start(0);
    rail.setSpeed(30);
    int boundaries = 0;
    for (int i = 0; i < 100; ++i) boundaries += rail.advance() == 1;
    check(near(rail.position().z, 3000), "linear rail travels 30 per update");
    check(boundaries == 2, "two points passed in 3000 units");
    // A turning route comes back from its end: the end resets the fraction, then it reverses.
    int ends = 0;
    for (int i = 0; i < 40; ++i) ends += rail.advance() == 2;
    check(ends == 1 && !rail.forward() && rail.position().z < 4000 && rail.position().z > 3700,
          "turning route reverses at its end");
    // A cyclic route closes back to its first point.
    auto loop = line(4, 1000, true);
    loop.points[3].position = {1000, 0, 1000};
    loop.points[2].position = {1000, 0, 0};
    loop.points[1].position = {0, 0, 1000};
    RailFollower ring(loop, 0);
    ring.start(3);
    ring.setSpeed(50);
    bool wrapped = false;
    for (int i = 0; i < 200; ++i) {
        ring.advance();
        wrapped = wrapped || ring.current() == 0;
    }
    check(wrapped && ring.forward(), "cyclic route wraps to its first point");
}

void smoothRail() {
    // Evenly spaced points on a line: the curve stays on it and the chord parameterisation keeps
    // the step close to the speed.
    auto route = line(6, 1000, false, true);
    RailFollower rail(route, 0);
    rail.start(0);
    rail.setSpeed(30);
    Vec3 last = rail.position();
    float slowest = 1e9f, fastest = 0;
    for (int i = 0; i < 120; ++i) {
        rail.advance();
        const float step = length(rail.position() - last);
        if (i > 1) slowest = std::min(slowest, step), fastest = std::max(fastest, step);
        last = rail.position();
        check(near(rail.position().x, 0) && near(rail.position().y, 0), "smooth route stays on a straight line");
    }
    check(slowest > 25 && fastest < 35, "smooth route moves near its speed, " + std::to_string(slowest) + " to " +
                                            std::to_string(fastest));
    check(near(length(rail.direction()), 1, 1e-4f) && rail.direction().z > .99f, "smooth tangent faces along the route");
    const auto rear = rail.behind(750);
    check(rear.position.z < rail.position().z - 700 && rear.position.z > rail.position().z - 800, "point behind on a smooth route");

    // A cyclic smooth square keeps moving around its corners at about its speed.
    ObjectRoute square{true, true, {}};
    for (const Vec3 p : {Vec3{0, 0, 0}, Vec3{2000, 0, 0}, Vec3{2000, 0, 2000}, Vec3{0, 0, 2000}}) square.points.push_back({p, 0, 0});
    RailFollower ring(square, 0);
    ring.start(0);
    ring.setSpeed(40);
    last = ring.position();
    bool steady = true;
    int passed = 0;
    for (int i = 0; i < 400; ++i) {
        passed += ring.advance() == 1;
        const float step = length(ring.position() - last);
        last = ring.position();
        steady = steady && finite(ring.position()) && step < 50 && (i < 2 || step > 30);
    }
    check(steady && passed >= 7, "smooth square route moves steadily, " + std::to_string(passed) + " points passed");
}

void zeroChords() {
    // A repeated point on linear and smooth, cyclic and turning routes: the follower stays finite,
    // keeps a unit heading and gets past it.
    for (const bool smooth : {false, true})
        for (const bool cyclic : {false, true}) {
            ObjectRoute route{smooth, cyclic, {}};
            for (const float z : {0.f, 1000.f, 1000.f, 2000.f, 2000.f}) route.points.push_back({{0, 0, z}, 0, 0});
            RailFollower rail(route, 0);
            rail.start(0);
            rail.setSpeed(50);
            bool sane = true;
            float farthest = 0;
            int turns = 0;
            for (int i = 0; i < 200; ++i) {
                turns += rail.advance() == 2;
                farthest = std::max(farthest, rail.position().z);
                sane = sane && finite(rail.position()) && near(length(rail.direction()), 1, 1e-3f);
                const auto rear = rail.behind(400);
                sane = sane && finite(rear.position);
            }
            const std::string name = std::string(smooth ? "smooth" : "linear") + (cyclic ? " cyclic" : " turning");
            check(sane, name + " route with repeated points stays finite");
            check(farthest > 1990, name + " route gets past its repeated point");
            if (!cyclic) check(turns >= 1, name + " route turns at its repeated end");
        }
    // Every point the same: nothing moves, and a vehicle on it still has a pose to draw.
    ObjectRoute still{false, false, {{{5, 0, 5}, 0, 0}, {{5, 0, 5}, 0, 0}}};
    CourseRoute course;
    course.objectRoutes.push_back(still);
    course.objects.push_back(vehicle(Traffic::carId, 0, 0, 30, 70));
    const auto objFlow = flow();
    Traffic traffic(course, objFlow, {}, {});
    bool sane = true;
    for (int i = 0; i < 20; ++i) {
        traffic.advance();
        const auto view = traffic.view()[0];
        sane = sane && finite(view.position) && finite(view.forward) && finite(view.up) && near(length(view.up), 1, 1e-3f);
    }
    check(sane, "a vehicle on a single point route stays finite");
}

void speedChanges() {
    // Points 2 and 3 carry the fast flag: the vehicle speeds up from 30 to 70 entering them and
    // slows again after.
    auto route = line(8, 600, true);
    route.points[2].setting2 = route.points[3].setting2 = 1;
    CourseRoute course;
    course.objectRoutes.push_back(route);
    course.objects.push_back(vehicle(Traffic::carId, 0, 0, 30, 70));
    const auto objFlow = flow();
    Traffic traffic(course, objFlow, {}, {});
    std::vector<float> steps;
    float z = traffic.view()[0].position.z;
    for (int i = 0; i < 120; ++i) {
        traffic.advance();
        steps.push_back(traffic.view()[0].position.z - z);
        z = traffic.view()[0].position.z;
    }
    bool fast = false, slowAgain = false;
    for (std::size_t i = 10; i < steps.size(); ++i) {
        if (near(steps[i], 70, .5f)) fast = true;
        if (fast && near(steps[i], 30, .5f)) slowAgain = true;
    }
    check(fast && slowAgain, "fast flag points raise the speed and the slow ones lower it");
}

void placements() {
    CourseRoute course;
    course.objectRoutes.push_back(line(6, 1000, false));
    course.objectRoutes.push_back(line(1, 1000, false));
    course.objects.push_back(vehicle(Traffic::carId, 0, 1, 30, 70, 2));
    course.objects.push_back(vehicle(Traffic::truckId, 0, 9, 30, 70));  // past the route's end
    course.objects.push_back(vehicle(Traffic::truckId, 5, 0, 30, 70));  // no such route
    course.objects.push_back(vehicle(Traffic::truckId, 1, 0, 30, 70));  // a one point route
    auto absent = vehicle(Traffic::carId, 0, 2, 30, 70);
    absent.presence = 6;  // not in one player races
    course.objects.push_back(absent);
    course.objects.push_back(vehicle(Traffic::bombId, 0, 3, 0, 0));
    course.objects.push_back(vehicle(Traffic::carId, 0, 4, 30, 70, 7));  // no such appearance
    const auto objFlow = flow();
    Traffic traffic(course, objFlow, {}, {});
    check(traffic.size() == 3, "only valid present placements drive, got " + std::to_string(traffic.size()));
    check(traffic.diagnostics().size() == 3, "invalid placements are reported");
    const auto start = traffic.view();
    check(start[0].row == 0 && start[1].row == 5 && start[2].row == 6, "views keep GOBJ rows in route order");
    check(start[0].variant == 2 && start[2].variant == 255 && !start[2].visible, "appearance settings");
    check(near(start[0].forward.z, 1, 1e-6f) && near(start[0].up.y, 1, 1e-6f) && near(start[1].forward.z, 1, 1e-6f),
          "before the first update vehicles face along their route");
    for (int i = 0; i < 50; ++i) traffic.advance();
    const auto later = traffic.view();
    check(near(later[1].position.z, 3000), "a bomb car with zero speeds stays on its point");
    // A car faces from behind it to the route point and sits half its length back.
    check(near(later[0].position.z, 1000 + 50 * 30 - 375, .5f), "car centre half its length behind the route point");
    check(near(later[0].forward.z, 1, 1e-3f) && near(later[0].up.y, 1, 1e-3f), "car faces along the route");
    check(traffic.view()[0].position.z == later[0].position.z, "views do not move the traffic");
}

void modeRules() {
    check(Traffic::highwayManager(false, 10, false, false) && !Traffic::highwayManager(false, 9, true, true),
          "PAL runs the highway manager on course slot 10 only");
    check(Traffic::highwayManager(true, 3, true, true) && !Traffic::highwayManager(true, 10, true, false) &&
              !Traffic::highwayManager(true, 10, false, true),
          "Retro Rewind runs it when the course has both vehicle models");

    CourseRoute course;
    course.objectRoutes.push_back(line(6, 2000, false));
    course.objects.push_back(vehicle(Traffic::carId, 0, 4, 30, 70));
    course.objects.push_back(vehicle(Traffic::bombId, 0, 0, 0, 0));
    course.objects.push_back(vehicle(Traffic::truckId, 0, 3, 30, 70));
    const auto objFlow = flow(), hitKart = table(false), hitKartObj = table(true);
    Traffic trial(course, objFlow, hitKart, hitKartObj, {true, true});
    Traffic race(course, objFlow, hitKart, hitKartObj, {false, false});
    check(trial.size() == 2 && trial.view()[0].row == 0 && trial.view()[1].row == 2 && trial.diagnostics().empty(),
          "Time Trials leave the bomb car out and keep cars and trucks");
    check(race.size() == 3, "other modes keep the bomb car");
    const auto racer = kart({0, 30, 0});
    bool trialHit = false, raceBlast = false;
    for (int i = 0; i < 5; ++i) {
        trial.advance(), race.advance();
        trialHit = trialHit || !trial.contacts(std::span(&racer, 1)).empty();
        for (const auto& hit : race.contacts(std::span(&racer, 1))) raceBlast = raceBlast || (hit.action == 7 && hit.row == 1);
    }
    check(!trialHit && raceBlast, "a kart on the bomb car's point is blasted outside Time Trials only");
}

void contacts() {
    // A car drives into a kart parked on its route, once crushing it and then passing over
    // during the 200 update immunity.
    CourseRoute course;
    course.objectRoutes.push_back(line(10, 2000, false));
    course.objects.push_back(vehicle(Traffic::carId, 0, 0, 30, 70));
    const auto objFlow = flow(), hitKart = table(false), hitKartObj = table(true);
    const auto racer = kart({0, 30, 3000});
    const auto pass = [&](TrafficRules rules, TrafficRacer who) {
        Traffic traffic(course, objFlow, hitKart, hitKartObj, rules);
        std::vector<TrafficHit> hits;
        std::vector<int> at;
        for (int i = 0; i < 260; ++i) {
            traffic.advance();
            for (const auto& hit : traffic.contacts(std::span(&who, 1))) hits.push_back(hit), at.push_back(i);
        }
        return std::pair(hits, at);
    };
    // Once its nose has passed under the kart, the immune kart is at most carried on the roof
    // (reaction 29).
    const auto [hits, at] = pass(managed, racer);
    const auto crushes = std::ranges::count(hits, 14, &TrafficHit::action);
    check(crushes == 1 && hits[0].action == 14 && hits[0].reaction == 30, "one crush (action 14) per pass, got " +
                                                                              std::to_string(crushes));
    const auto roof = [](const TrafficHit& h) { return h.reaction == 29 && h.action == -1 && h.push.y > .9f; };
    check(!hits.empty() && std::all_of(hits.begin() + 1, hits.end(), roof),
          "after the crush the kart only rides the roof");
    // The car's capsule tip reaches 450 ahead of its centre, which sits 375 behind the route point.
    check(!at.empty() && at[0] > 50 && at[0] < 100, "crush when the car's nose reaches the kart");
    check(!hits.empty() && hits[0].push.x == 0 && hits[0].push.y == 0 && hits[0].push.z == 0,
          "a crush leaves no push");

    // Without the highway manager nothing grants immunity: every touching update reacts.
    const auto [unmanaged, unmanagedAt] = pass({}, racer);
    check(std::ranges::count(unmanaged, 14, &TrafficHit::action) > 1 && !unmanagedAt.empty() && !at.empty() &&
              unmanagedAt[0] == at[0],
          "without the manager every touching update reacts");

    // An inactive racer is not checked.
    auto parked = racer;
    parked.active = false;
    check(pass(managed, parked).first.empty(), "an inactive racer takes nothing");

    // A star kart takes nothing and the car is knocked up off its route.
    Traffic starred(course, objFlow, hitKart, hitKartObj, managed);
    const auto star = kart({0, 30, 3000}, 1);
    bool knocked = false;
    for (int i = 0; i < 120; ++i) {
        starred.advance();
        check(starred.contacts(std::span(&star, 1)).empty(), "a star kart takes no reaction");
        knocked = knocked || starred.view()[0].position.y > 50;
    }
    check(knocked, "a star kart knocks the car into the air");

    // Without the hit tables nothing reacts.
    Traffic silent(course, objFlow, {}, {}, managed);
    for (int i = 0; i < 120; ++i) {
        silent.advance();
        check(silent.contacts(std::span(&racer, 1)).empty(), "no tables, no reactions");
    }
}

void swipes() {
    // A kart beside the car when it starts is swiped (reaction 25, action 5) with the push
    // cleared. The knock lies across the car's stored speed (+0x168) in the plane of the
    // racer's up. Point 1's fast flag speeds the car up on its first update, which stores 70
    // along +z; without it the stored speed keeps the starting point (0) as the base speed while
    // the car moves 30 per update, and the knock falls back to world up.
    CourseRoute course;
    course.objectRoutes.push_back(line(10, 2000, false));
    course.objectRoutes[0].points[1].setting2 = 1;
    course.objectRoutes.push_back(line(10, 2000, false));
    course.objects.push_back(vehicle(Traffic::carId, 0, 0, 30, 70));
    const auto objFlow = flow(), hitKart = table(false), hitKartObj = table(true);
    const auto first = [&](unsigned route, TrafficRacer who) {
        course.objects[0].route = std::uint8_t(route);
        Traffic traffic(course, objFlow, hitKart, hitKartObj, managed);
        traffic.advance();
        const auto hits = traffic.contacts(std::span(&who, 1));
        return hits.empty() ? TrafficHit{} : hits[0];
    };
    const auto zero = [](Vec3 v) { return v.x == 0 && v.y == 0 && v.z == 0; };
    auto beside = kart({250, 30, -200});
    const auto level = first(0, beside);
    check(level.action == 5 && level.reaction == 25 && zero(level.push), "a kart beside the car is swiped");
    check(level.knock.x == knockDirection({}, {0, 0, 70}, {0, 1, 0}).x && near(level.knock.x, -1, 1e-6f) &&
              level.knock.y == 0 && level.knock.z == 0,
          "swipe knock across the stored speed");
    const float s = .2f, c = std::sqrt(1 - s * s);
    beside.up = {s, c, 0};
    const auto sloped = first(0, beside);
    check(sloped.action == 5 && near(sloped.knock.x, -c, 1e-6f) && near(sloped.knock.y, s, 1e-6f) &&
              near(sloped.knock.z, 0, 1e-6f),
          "swipe knock tilts with the racer's up");
    const auto stale = first(1, kart({250, 30, -200}));
    check(stale.action == 5 && stale.knock.x == 0 && stale.knock.y == 1 && stale.knock.z == 0,
          "a zero stored speed knocks up, whatever the car's motion");
    const auto crush = first(0, kart({200, 30, 0}));
    check(crush.action == 14 && zero(crush.knock), "a crush has no knock");
}

void megaAndRoof() {
    // A Mega kart against a truck: the wall push (reaction 8) has no KartAction and keeps its
    // direction, and the truck drives on.
    CourseRoute course;
    course.objectRoutes.push_back(line(10, 2000, false));
    course.objects.push_back(vehicle(Traffic::truckId, 0, 0, 30, 70));
    const auto objFlow = flow(), hitKart = table(false), hitKartObj = table(true);
    Traffic traffic(course, objFlow, hitKart, hitKartObj, managed);
    const auto mega = kart({0, 30, 3000}, 2, 2);
    bool pushed = false, harmed = false;
    for (int i = 0; i < 120; ++i) {
        traffic.advance();
        for (const auto& hit : traffic.contacts(std::span(&mega, 1))) {
            pushed = pushed || (hit.reaction == 8 && hit.action == -1 && near(length(hit.push), 1, 1e-3f));
            harmed = harmed || hit.action >= 0;
        }
    }
    check(pushed && !harmed, "a Mega kart gets the truck's wall push with its direction and no damage");

    // A kart above a parked car rides its roof (reaction 29), pushed up.
    CourseRoute still;
    still.objectRoutes.push_back(line(4, 2000, false));
    still.objects.push_back(vehicle(Traffic::carId, 0, 0, 0, 0));
    Traffic parked(still, objFlow, hitKart, hitKartObj, managed);
    parked.advance();
    const auto car = parked.view()[0];
    const auto rider = kart(car.position + Vec3{0, 420, 100});
    const auto hits = parked.contacts(std::span(&rider, 1));
    check(hits.size() == 1 && hits[0].reaction == 29 && hits[0].action == -1 && hits[0].push.y > .9f,
          "a kart on the roof is carried, pushed up");
    // The box shrinks by the hull margin 70 on each side (twice along Y) and the contact grows by
    // it again, so the roof stands 2 * 240 - 70 above the box centre. A margin of 0.345 would
    // raise it by about 70 and still touch this kart.
    const auto above = kart(car.position + Vec3{0, 580, 100});
    check(parked.contacts(std::span(&above, 1)).empty(), "the roof is lowered by the hull margin 70");
}

void truckGate() {
    // A parked truck stretched along its length (capsule half 1000, tip 1490 ahead) touches a kart
    // well past the broad search, so the search decides: 1100 + 25 + 140 = 1265 ahead is kept,
    // endpoint included, and 1266 is not.
    CourseRoute course;
    course.objectRoutes.push_back(line(4, 4000, false));
    course.objects.push_back(vehicle(Traffic::truckId, 0, 0, 0, 0, 0, {1, 2, 1}));
    const auto objFlow = flow(), hitKart = table(false), hitKartObj = table(true);
    const auto hitAt = [&](float ahead, float radius = kartRadius) {
        Traffic traffic(course, objFlow, hitKart, hitKartObj, managed);
        traffic.advance();
        const auto truck = traffic.view()[0];
        auto racer = kart(truck.position + Vec3{0, 0, ahead});
        racer.radius = radius;
        const auto hits = traffic.contacts(std::span(&racer, 1));
        return hits.size() == 1 && hits[0].action == 14;
    };
    check(hitAt(1265), "a truck reaches a kart 1265 ahead, endpoint included");
    check(!hitAt(1266), "a truck does not reach a kart 1266 ahead");
    check(hitAt(1266, kartRadius + 1), "a kart one larger is reached 1266 ahead");
}

// A bomb car parked on the origin bursts under racer 0; racer 1 waits at an offset.
bool blasted(Vec3 offset, float scale = 1, TrafficRules rules = managed) {
    CourseRoute course;
    course.objectRoutes.push_back(line(4, 4000, false));
    course.objects.push_back(vehicle(Traffic::bombId, 0, 0, 0, 0));
    const auto objFlow = flow(), hitKart = table(false), hitKartObj = table(true);
    Traffic traffic(course, objFlow, hitKart, hitKartObj, rules);
    const std::array racers{kart({0, 0, 0}), kart(offset, 0, scale)};
    bool hit = false;
    for (int i = 0; i < 10; ++i) {
        traffic.advance();
        for (const auto& h : traffic.contacts(racers)) hit = hit || (h.racer == 1 && h.action == 7);
    }
    return hit;
}

void searchGate() {
    // The burst reaches 1250 but the broad search keeps only vehicles within 400 plus the kart's
    // 25 + 140 on each of X and Z, endpoints included, at any height.
    check(blasted({565, 0, 0}) && blasted({0, 0, -565}), "the search reach is inclusive on X and Z");
    check(!blasted({566, 0, 0}) && !blasted({0, 0, 566}), "past the search reach the blast misses");
    check(blasted({560, 0, 560}), "the search is square: a diagonal 792 away is kept");
    check(!blasted({560, 0, 570}) && !blasted({-570, 0, 560}), "one axis past the reach is enough to miss");
    check(blasted({0, 900, 0}), "the search has no height test");
    // The kart's part scales: a reduced kart reaches 25 + 70, a large one 25 + 280.
    check(blasted({500, 0, 0}) && !blasted({500, 0, 0}, .5f), "a reduced kart's search reach shrinks");
    check(!blasted({600, 0, 0}) && blasted({600, 0, 0}, 2), "a large kart's search reach grows");
}

void bombs() {
    CourseRoute course;
    course.objectRoutes.push_back(line(10, 2000, false));
    course.objects.push_back(vehicle(Traffic::bombId, 0, 0, 30, 70));
    const auto objFlow = flow(), hitKart = table(false), hitKartObj = table(true);
    Traffic traffic(course, objFlow, hitKart, hitKartObj, managed);
    const auto racer = kart({0, 30, 2600});
    int blastAt = -1, blasts = 0, hiddenFor = 0, back = -1;
    bool pushless = true;
    for (int i = 0; i < 500; ++i) {
        traffic.advance();
        for (const auto& hit : traffic.contacts(std::span(&racer, 1))) {
            blasts += hit.action == 7;
            pushless = pushless && hit.push.x == 0 && hit.push.y == 0 && hit.push.z == 0;
            if (blastAt < 0) blastAt = i;
        }
        const auto view = traffic.view()[0];
        if (blastAt >= 0 && !view.visible) ++hiddenFor;
        if (blastAt >= 0 && back < 0 && view.visible) back = i;
    }
    check(blastAt > 0 && blasts > 0 && pushless, "touching a bomb car blasts the kart (action 7) without a push");
    check(back > blastAt + 290 && back < blastAt + 320, "the bomb car grows back after 300 updates, at " +
                                                           std::to_string(back - blastAt));
    check(hiddenFor >= 290, "hidden while it waits");

    // A burst throws a car beside it only with the highway manager.
    const auto thrown = [&](TrafficRules rules) {
        CourseRoute pair;
        pair.objectRoutes.push_back(line(4, 4000, false));
        pair.objects.push_back(vehicle(Traffic::bombId, 0, 0, 0, 0));
        pair.objects.push_back(vehicle(Traffic::carId, 0, 0, 0, 0));
        Traffic t(pair, objFlow, hitKart, hitKartObj, rules);
        const auto trigger = kart({0, 0, 0});
        float highest = 0;
        for (int i = 0; i < 60; ++i) {
            t.advance();
            t.contacts(std::span(&trigger, 1));
            highest = std::max(highest, t.view()[1].position.y);
        }
        return highest > 50;
    };
    check(thrown(managed) && !thrown({}), "a burst throws nearby traffic only with the manager");
}

void immunity() {
    // Two karts on one car's route: the first crush makes only that kart immune, so the car
    // crushes the second kart 600 units on during the first kart's 200 updates.
    CourseRoute course;
    course.objectRoutes.push_back(line(10, 2000, false));
    course.objects.push_back(vehicle(Traffic::carId, 0, 0, 30, 70));
    const auto objFlow = flow(), hitKart = table(false), hitKartObj = table(true);
    Traffic traffic(course, objFlow, hitKart, hitKartObj, managed);
    const std::array racers{kart({0, 30, 3000}), kart({0, 30, 3600})};
    std::array<int, 2> crushes{}, first{-1, -1};
    for (int i = 0; i < 300; ++i) {
        traffic.advance();
        for (const auto& hit : traffic.contacts(racers))
            if (hit.action == 14) {
                ++crushes[hit.racer];
                if (first[hit.racer] < 0) first[hit.racer] = i;
            }
    }
    check(crushes[0] == 1 && crushes[1] == 1, "each kart is crushed once, got " + std::to_string(crushes[0]) + " and " +
                                                   std::to_string(crushes[1]));
    check(first[1] > first[0] && first[1] - first[0] < 200, "the second crush lands within the first kart's immunity");
}

void isolation() {
    // A Time Trial ghost and the player meet traffic apart: with normal karts nothing a racer
    // touches changes the vehicles, so a ghost alone (Watch) and beside an idle player
    // (Challenge) takes the same hits, and the player's own hits stay its own.
    CourseRoute course;
    course.objectRoutes.push_back(line(10, 2000, false));
    course.objects.push_back(vehicle(Traffic::carId, 0, 0, 30, 70));
    const auto objFlow = flow(), hitKart = table(false), hitKartObj = table(true);
    const auto run = [&](std::span<const TrafficRacer> racers, unsigned who) {
        Traffic traffic(course, objFlow, hitKart, hitKartObj, managed);
        std::vector<std::pair<int, int>> hits;
        std::vector<float> poses;
        for (int i = 0; i < 300; ++i) {
            traffic.advance();
            for (const auto& hit : traffic.contacts(racers))
                if (hit.racer == who) hits.emplace_back(i, hit.reaction);
            const Vec3 at = traffic.view()[0].position;
            poses.insert(poses.end(), {at.x, at.y, at.z});
        }
        return std::pair(hits, poses);
    };
    const std::array watch{kart({0, 30, 3000})};
    const std::array challenge{kart({0, 30, 4200}), kart({0, 30, 3000})};
    const auto [alone, alonePoses] = run(watch, 0);
    const auto [ghost, ghostPoses] = run(challenge, 1);
    const auto [player, playerPoses] = run(challenge, 0);
    const std::array playerOnly{kart({0, 30, 4200})};
    const auto [solo, soloPoses] = run(playerOnly, 0);
    check(!alone.empty() && alone == ghost && alonePoses == ghostPoses, "the ghost meets traffic as when alone");
    check(!player.empty() && player == solo && player.front().first != alone.front().first,
          "the player's hits are its own");
}

void presence() {
    // enable.cobj shows the car on the second lap only: racer 0, still on the first lap, passes
    // through it while racer 1 is crushed.
    CourseRoute course;
    course.objectRoutes.push_back(line(10, 2000, false));
    auto car = vehicle(Traffic::carId, 0, 0, 30, 70);
    car.presence = std::uint16_t(1 | 1 << 3 | 1 << 6 | 1 << 9);
    course.objects.push_back(car);
    course.stage.laps = 3;
    course.checkpoints.resize(16);
    const native::Archive marker{{"enable.cobj", {}}};
    const native::course::ObjectConditions conditions(course, marker);
    const std::array standings{native::course::RaceStanding{1, 0, 1}, native::course::RaceStanding{2, 0, 2}};
    const auto rows = conditions.presence(standings, 3, 0);
    check(!rows.collides(0, 0) && rows.collides(0, 1), "the condition hides the car from racer 0 only");
    const auto objFlow = flow(), hitKart = table(false), hitKartObj = table(true);
    Traffic traffic(course, objFlow, hitKart, hitKartObj, managed);
    const std::array racers{kart({0, 30, 3000}), kart({0, 30, 3000})};
    std::array<int, 2> hits{};
    for (int i = 0; i < 200; ++i) {
        traffic.advance();
        for (const auto& hit : traffic.contacts(racers, rows)) hits[hit.racer] += hit.action == 14;
    }
    check(hits[0] == 0 && hits[1] == 1, "presence decides per racer, got " + std::to_string(hits[0]) + " and " +
                                            std::to_string(hits[1]));
}

}  // namespace

int main() {
    vehicleGeometry();
    linearRail();
    smoothRail();
    zeroChords();
    speedChanges();
    placements();
    modeRules();
    contacts();
    swipes();
    megaAndRoof();
    searchGate();
    truckGate();
    bombs();
    immunity();
    isolation();
    presence();
    if (failures) {
        std::fprintf(stderr, "check_traffic: %d failures\n", failures);
        return EXIT_FAILURE;
    }
    std::puts("check_traffic: ok");
    return EXIT_SUCCESS;
}
