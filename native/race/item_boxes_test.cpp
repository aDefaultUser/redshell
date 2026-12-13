// Route rails and the specialized item boxes (118, 201, 212, 213, 238) on synthetic routes.
// check_item_boxes takes no arguments and reads no files.
#include <array>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "archive.hpp"
#include "course_extensions.hpp"
#include "item_boxes.hpp"
#include "race_frame.hpp"
#include "race_items.hpp"
#include "rank_manager.hpp"

using namespace native::race;

namespace {

int failures = 0;
void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        std::printf("FAIL %s\n", what.c_str());
    }
}
bool near(Vec3 a, Vec3 b, float tolerance = .01f) {
    return std::abs(a.x - b.x) <= tolerance && std::abs(a.y - b.y) <= tolerance && std::abs(a.z - b.z) <= tolerance;
}
bool finite(Vec3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

ObjectRoute makeRoute(std::vector<Vec3> at, bool cyclic, bool smooth = false) {
    ObjectRoute route{smooth, cyclic, {}};
    for (auto p : at) route.points.push_back({p, 0, 0});
    return route;
}

// ObjFlow.bin rows for the box objects with their sphere radii.
std::vector<std::uint8_t> flowFile(bool withBox = true) {
    const std::vector<std::pair<std::uint16_t, std::uint16_t>> rows{
        {101, 215}, {118, 215}, {201, 235}, {212, 235}, {213, 115}, {238, 235}};
    std::vector<std::uint8_t> flow(2);
    for (const auto& [id, radius] : rows) {
        if (id == 101 && !withBox) continue;
        std::vector<std::uint8_t> row(0x74);
        row[0] = std::uint8_t(id >> 8), row[1] = std::uint8_t(id);
        row[0x6b] = 1;
        row[0x6c] = std::uint8_t(radius >> 8), row[0x6d] = std::uint8_t(radius);
        flow.insert(flow.end(), row.begin(), row.end());
        ++flow[1];
    }
    return flow;
}

CourseObject object(std::uint16_t id, std::uint16_t route, std::array<std::int16_t, 8> settings, Vec3 at = {}) {
    CourseObject o{};
    o.id = id;
    o.route = route;
    o.position = at;
    o.scale = {1, 1, 1};
    for (unsigned i = 0; i < 8; ++i) o.settings[i] = std::uint16_t(settings[i]);
    o.presence = 63;
    return o;
}

void rails() {
    // Straight and open: 0.3 of the first 100 unit segment per update, a carried remainder,
    // the end two segments later and the way back.
    BoxRail open(makeRoute({{0, 0, 0}, {100, 0, 0}, {100, 0, 100}}, false), 30);
    std::vector<BoxRail::Signal> signals;
    for (unsigned i = 0; i < 7; ++i) signals.push_back(open.advance());
    using S = BoxRail::Signal;
    check(signals == std::vector<S>{S::moved, S::moved, S::moved, S::passed, S::moved, S::moved, S::ended},
          "open rail signals");
    check(open.advance() == S::moved && near(open.position(), {100, 0, 70}), "open rail returns");
    check(std::abs(open.length() - 200) < .01f, "open rail length");

    // A loop never ends and includes its closing side.
    BoxRail loop(makeRoute({{0, 0, 0}, {100, 0, 0}, {100, 0, 100}}, true), 30);
    bool ended = false, inside = true;
    for (unsigned i = 0; i < 2000; ++i) {
        ended = ended || loop.advance() == S::ended;
        const auto p = loop.position();
        inside = inside && finite(p) && p.x > -40 && p.x < 140 && p.z > -40 && p.z < 140;
    }
    check(!ended && inside, "loop rail");
    check(std::abs(loop.length() - (200 + std::sqrt(20000.f))) < .05f, "loop rail length");

    // Starts: the last point of an open route heads back, outside the route wraps around.
    open.start(0, 2);
    open.advance();
    check(near(open.position(), {100, 0, 70}), "start on the last point");
    for (const int bad : {3, 44, -1}) {
        open.start(0, bad);
        const Vec3 expected = bad == 3 ? Vec3{0, 0, 0} : Vec3{100, 0, 100};
        check(near(open.point().position, expected, 0) && near(open.position(), expected, 0),
              "start outside the route " + std::to_string(bad));
    }

    // Curves: through every point, a little longer than the chords, finite and bounded.
    const std::vector<Vec3> square{{0, 0, 0}, {1000, 0, 0}, {1000, 0, 1000}, {0, 0, 1000}};
    for (const bool cyclic : {true, false}) {
        BoxRail curve(makeRoute(square, cyclic, true), 25);
        const float chords = cyclic ? 4000.f : 3000.f;
        check(curve.length() > chords && curve.length() < chords * 1.2f, "curve length " + std::to_string(cyclic));
        unsigned passed = 0, ends = 0;
        bool ok = true;
        float nearest = 1e9f;
        for (unsigned i = 0; i < 1000; ++i) {
            const auto signal = curve.advance();
            passed += signal != S::moved;
            ends += signal == S::ended;
            const auto p = curve.position();
            ok = ok && finite(p) && p.x > -300 && p.x < 1300 && p.z > -300 && p.z < 1300 && std::abs(p.y) < 1e-3f;
            nearest = std::min(nearest, std::hypot(p.x - 1000, p.z - 1000));
        }
        check(ok && passed >= 6 && nearest < 30, "curve motion " + std::to_string(cyclic));
        check(cyclic ? ends == 0 : ends >= 1, "curve ends " + std::to_string(cyclic));
    }

    // Point speeds ease in while a launched box rides the route.
    auto ramp = makeRoute({{0, 0, 0}, {1000, 0, 0}, {2000, 0, 0}}, false);
    ramp.points[1].setting1 = 100;
    BoxRail eased(ramp, 10);
    eased.easeSpeeds();
    float last = 0, first = -1, late = 0;
    for (unsigned i = 0; i < 200; ++i) {
        eased.advance();
        const float moved = eased.position().x - last;
        last = eased.position().x;
        if (i == 1) first = moved;
        if (eased.position().x > 1100 && late == 0) late = moved;
    }
    check(std::abs(first - 10) < .5f && late > 90, "eased point speeds");
}

struct Course {
    CourseRoute route;
    std::vector<std::uint8_t> flow = flowFile();
};

void pathBox() {
    // 201 from point 1 at speed 20; point 2 has speed 50 and point 3 restarts the route.
    Course c;
    c.route.objectRoutes.push_back(makeRoute({{0, 0, 0}, {1000, 0, 0}, {2000, 0, 0}, {3000, 0, 0}}, false));
    c.route.objectRoutes[0].points[2].setting1 = 50;
    c.route.objectRoutes[0].points[3].setting2 = 1;
    c.route.objects.push_back(object(201, 0, {20, 0, 0, 0, 1, 0, 0, 0}, {5000, 5000, 5000}));
    ItemBoxes boxes(c.route, c.flow);
    auto& b = boxes.boxes()[0];
    check(near(b.center, {1000, 180, 0}) && b.radius == 235 * .9f && b.counter == 0, "201 start");
    boxes.update();
    check(near(b.center, {1020, 180, 0}, .1f), "201 moves from its first update");
    boxes.update();
    check(std::abs(b.center.x - 1040) < .1f, "201 speed");
    unsigned restart = 0;
    float fast = 0;
    for (unsigned t = 3; t < 200 && !restart; ++t) {
        const float x = b.center.x;
        boxes.update();
        if (x > 2100 && x < 2800) fast = b.center.x - x;
        if (b.jumped) restart = t;
    }
    check(std::abs(fast - 50) < .5f, "201 point speed override");
    check(restart && !b.active && b.counter == 0 && near(b.center, {0, 180, 0}), "201 restart takes the box");
    check(b.view().visible, "taken on its update, drawn once more");
    boxes.update();
    check(!b.view().visible && !b.collidable(), "201 hidden after its restart");
    for (unsigned t = 0; t < 150; ++t) boxes.update();
    check(b.active && b.counter == 0 && !b.view().visible, "201 returns after 150");
    for (unsigned t = 0; t < 10; ++t) boxes.update();
    check(b.collidable() && b.view().visible, "201 collides from its tenth update");

    // Out of range and absent routes: the box starts at point 0 or stays at its marker.
    Course odd;
    odd.route.objectRoutes.push_back(makeRoute({{0, 0, 0}, {100, 0, 0}}, false));
    odd.route.objects.push_back(object(201, 0, {20, 0, 0, 0, 4, 0, 0, 0}));
    odd.route.objects.push_back(object(201, 0, {20, 0, 0, 0, -1, 0, 0, 0}));
    odd.route.objects.push_back(object(201, 7, {20, 0, 0, 0, 0, 0, 0, 0}, {9, 9, 9}));
    odd.route.objects.push_back(object(201, 0xffff, {20, 0, 0, 0, 0, 0, 0, 0}, {8, 8, 8}));
    ItemBoxes guarded(odd.route, odd.flow);
    const auto& all = guarded.boxes();
    // Start 4 of two points is point 0, start -1 the last point, which heads back.
    check(all.size() == 4 && near(all[0].center, {0, 180, 0}) && near(all[1].center, {100, 180, 0}),
          "out of range starts");
    guarded.update();
    check(near(all[0].center, {20, 180, 0}, .01f) && near(all[1].center, {80, 180, 0}, .01f), "out of range moves");
    for (unsigned t = 0; t < 30; ++t) guarded.update();
    check(near(all[2].center, {9, 189, 9}) && near(all[3].center, {8, 188, 8}), "routeless 201 stays put");
}

void launchedBoxes() {
    // 212: three boxes, the first after 10 updates and one every 30, 60 updates to the end.
    Course c;
    c.route.objectRoutes.push_back(makeRoute({{0, 0, 0}, {605, 0, 0}}, false));
    c.route.objects.push_back(object(212, 0, {10, 0, 0, 0, 10, 30, 3, 0}, {50, 50, 50}));
    ItemBoxes boxes(c.route, c.flow);
    auto all = boxes.boxes();
    check(all.size() == 3 && all[0].row == 0 && all[2].row == 0, "212 boxes and row");
    std::vector<unsigned> shown(3, 0), firstShown(3, 0);
    bool stationaryShown = false;
    for (unsigned t = 1; t <= 100; ++t) {
        boxes.update();
        for (unsigned i = 0; i < 3; ++i) {
            const auto& b = boxes.boxes()[i];
            const auto v = b.view();
            if (v.visible) {
                ++shown[i];
                if (!firstShown[i]) firstShown[i] = t;
                stationaryShown = stationaryShown || near(v.center, {50, 50 + 180 + 3, 50});
            }
            check(v.visible == b.collidable(), "212 drawn exactly while solid");
        }
    }
    check(firstShown == std::vector<unsigned>{11, 41, 71}, "212 launch order and timing");
    check(shown[0] == 61 && shown[1] == 60 && shown[2] == 30, "212 travel to the end");
    check(!stationaryShown, "no box drawn at the marker");
    boxes.update();
    check(boxes.boxes()[0].view().visible && boxes.boxes()[0].view().jumped, "212 relaunch restarts the first box");

    // A hit stops a 212 box until its next launch.
    auto& second = boxes.boxes()[2];
    check(second.collidable(), "third box moving");
    second.hit();
    boxes.update();
    check(!second.view().visible && !second.collidable() && second.carried == ItemBox::Carried::stopped, "212 hit stops");

    // 213: hidden in its block, shown from the point with second setting 2, hidden but moving
    // after a hit and shown again at the next such point.
    Course line;
    line.route.objectRoutes.push_back(makeRoute({{0, 0, 0}, {300, 0, 0}, {600, 0, 0}, {900, 0, 0}}, false));
    line.route.objectRoutes[0].points[1].setting2 = 2;
    line.route.objectRoutes[0].points[2].setting2 = 2;
    line.route.objects.push_back(object(213, 0, {11, 0, 0, 0, 5, 500, 2, 0}));
    ItemBoxes press(line.route, line.flow);
    auto& b = press.boxes()[0];
    check(press.boxes().size() == 2 && b.radius == 215 * .9f, "213 boxes use the plain box sphere");
    unsigned revealed = 0, again = 0, stopped = 0;
    for (unsigned t = 1; t <= 120; ++t) {
        press.update();
        if (b.collidable() && !revealed) revealed = t;
        if (revealed && !again && t == revealed + 5) b.hit();
        if (revealed && t > revealed + 5 && b.collidable() && !again) again = t;
        if (again && b.carried == ItemBox::Carried::stopped && !stopped) stopped = t;
    }
    // At 11 per update the box passes 300, 600 and 900 on updates 33, 60 and 87 after its
    // launch on update 5, and shows or stops from the next.
    check(revealed == 34, "213 shown after the first marked point " + std::to_string(revealed));
    check(again == 61 && b.active, "213 shown again after a hit " + std::to_string(again));
    check(stopped == 87 && !b.collidable(), "213 stops at its end " + std::to_string(stopped));

    // Zero and negative counts: five and none.
    Course counts;
    counts.route.objectRoutes.push_back(makeRoute({{0, 0, 0}, {600, 0, 0}}, false));
    counts.route.objects.push_back(object(212, 0, {10, 0, 0, 0, 1, 1, 0, 0}));
    counts.route.objects.push_back(object(213, 0, {10, 0, 0, 0, 1, 1, -2, 0}));
    ItemBoxes five(counts.route, counts.flow);
    for (unsigned t = 0; t < 20; ++t) five.update();
    check(five.boxes().size() == 5, "212 count zero means five");
}

void waveBox() {
    // 238: waits 5 updates, starts moving on the next, crosses its 1000 unit route over half a
    // turn at one degree per update and comes back.
    Course c;
    c.route.objectRoutes.push_back(makeRoute({{0, 0, 0}, {1000, 0, 0}}, false));
    c.route.objects.push_back(object(238, 0, {360, 0, 0, 0, 5, 0, 0, 0}, {-500, 0, 0}));
    ItemBoxes boxes(c.route, c.flow);
    auto& b = boxes.boxes()[0];
    unsigned start = 0, far = 0;
    float farthest = 0;
    for (unsigned t = 1; t <= 400; ++t) {
        const Vec3 before = b.center;
        boxes.update();
        if (!start && !near(before, b.center, 0)) start = t;
        if (b.center.x > farthest) farthest = b.center.x, far = t;
    }
    check(start == 7, "238 moves from its seventh update " + std::to_string(start));
    check(farthest > 999 && far >= 185 && far <= 188, "238 reaches the end at " + std::to_string(far));
    check(b.center.x < 300, "238 comes back");
}

void groundBox() {
    // A floor at y = 0: the sphere query pushes up by its depth.
    const GroundProbe floor = [](Vec3 at, float radius) -> std::optional<Landing> {
        if (at.y >= radius) return std::nullopt;
        return Landing{{0, radius - at.y, 0}, {}};
    };
    Course c;
    c.route.objects.push_back(object(118, 0xffff, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 1000, 0}));
    c.route.objects.push_back(object(118, 0xffff, {0, 0, 0, 0, 0, 0, 20, 0}, {0, 1000, 0}));
    c.route.objects.push_back(object(118, 0xffff, {0, 0, 0, 0, 0, 0, 0, 0}, {0, -500, 0}));
    ItemBoxes boxes(c.route, c.flow);
    boxes.settle(floor);
    const auto all = boxes.boxes();
    // 1180 down to 180, 35 deep: 180 - 35 + 180. With 20 more: 1200 down to 200, 15 deep.
    check(all[0].center.y == 325 && all[1].center.y == 200 - 15 + 180 + 20, "118 drop");
    check(all[2].center.y == -320, "118 below zero stays");
    Course none = c;
    ItemBoxes air(none.route, none.flow);
    air.settle([](Vec3, float) -> std::optional<Landing> { return std::nullopt; });
    check(air.boxes()[0].center.y == -20, "118 without contact stops below zero");
    ItemBoxes unset(none.route, none.flow);
    unset.settle({});
    check(unset.boxes()[0].center.y == 1180, "118 without a course stays at its marker");

    // On a moving support a box rides along from the next object update: here the first box
    // lands on a lift that rises 3 units per update and the second on fixed ground at y = 200.
    // The box that never landed stays put.
    float rise = 0;
    ItemBoxes riding(c.route, c.flow);
    riding.settle([&](Vec3 at, float radius) -> std::optional<Landing> {
        if (at.y >= radius) return std::nullopt;
        if (at.y == 200) return Landing{{0, radius - at.y, 0}, {}};
        return Landing{{0, radius - at.y, 0}, [&rise](Vec3 p) { return p + Vec3{0, rise, 0}; }};
    });
    check(riding.boxes()[0].center.y == 325, "118 lands on its support");
    rise = 30;
    check(riding.boxes()[0].center.y == 325, "a support moves the box only in an update");
    for (unsigned t = 1; t <= 10; ++t) {
        rise = 3.f * float(t);
        riding.update();
    }
    const auto ridden = riding.boxes();
    check(ridden[0].center.y == 355 && !ridden[0].jumped, "118 rides its moving support");
    check(ridden[1].center.y == 385 && ridden[2].center.y == -320, "118 on fixed ground stays");

    // On slot 0x24 (8082945C) a carried box keeps its landing x and z and follows the height.
    for (const bool pin : {false, true}) {
        Vec3 shift{};
        ItemBoxes sliding(c.route, c.flow);
        sliding.settle([&](Vec3 at, float radius) -> std::optional<Landing> {
            if (at.y >= radius) return std::nullopt;
            return Landing{{0, radius - at.y, 0}, [&shift](Vec3 p) { return p + shift; }};
        }, pin);
        shift = {40, 6, -25};
        sliding.update();
        const auto box = sliding.boxes()[0];
        check(box.center.y == 331 && (pin ? box.center.x == 0 && box.center.z == 0 : box.center.x == 40),
              pin ? "slot 0x24 pins x and z" : "other slots move with the support");
    }
}

void order() {
    // Rows in order, a launcher's boxes together, absent placements left out.
    CourseRoute route;
    route.objectRoutes.push_back(makeRoute({{0, 0, 0}, {600, 0, 0}}, false));
    route.objects.push_back(object(101, 0xffff, {}));
    route.objects.push_back(object(212, 0, {10, 0, 0, 0, 1, 1, 2, 0}));
    route.objects.push_back(object(301, 0xffff, {}));
    auto absent = object(238, 0, {360, 0, 0, 0, 0, 0, 0, 0});
    absent.presence = 62;
    route.objects.push_back(absent);
    route.objects.push_back(object(201, 0, {10, 0, 0, 0, 0, 0, 0, 0}));
    const auto slots = itemBoxSlots(route);
    check(slots.size() == 4 && slots[0].row == 0 && slots[1].row == 1 && slots[2].child == 1 && slots[3].row == 4,
          "slot order");
    // A table without the plain box still works while every box finds its own row.
    route.objects.erase(route.objects.begin());
    ItemBoxes own(route, flowFile(false));
    check(own.boxes().size() == 3 && own.boxes()[2].radius == 235 * .9f, "own ObjFlow rows");
}

// RaceItems with one moving box and twelve parked karts.
struct Race {
    CourseRoute route;
    std::vector<std::uint8_t> slot, flow = flowFile();
    RaceFrame frame;
    cpu::Random random{0x542d304d};
    std::optional<RaceItems> items;

    explicit Race(ItemRules rules = {}) {
        slot = {6};
        for (unsigned t = 0; t < 6; ++t) {
            const unsigned places = t == 5 ? 16 : 12;
            slot.push_back(std::uint8_t(places));
            slot.push_back(itemKinds);
            for (unsigned item = 0; item < itemKinds; ++item)
                for (unsigned p = 0; p < places; ++p) slot.push_back(item == unsigned(Item::banana) ? 10 : 0);
        }
        route.objectRoutes.push_back(makeRoute({{0, 0, 0}, {4000, 0, 0}}, false));
        route.objects.push_back(object(201, 0, {20, 0, 0, 0, 0, 0, 0, 0}, {-3000, 0, 0}));
        items.emplace(route, slot, flow, false, rules);
        for (unsigned i = 0; i < 12; ++i) {
            auto& racer = frame.racers[i];
            racer.entry.vehicleId = 1;
            racer.place = i + 1;
            racer.pose = {1, 0, 0, 0, 0, 1, 0, 100, 0, 0, 1, 0};
            racer.pose[3] = -100000.f * float(i + 1);
        }
    }
    unsigned step(bool racing = true, const native::course::ObjectPresence& presence = {}) {
        return items->step(frame, 0xfff, 0, random, racing, presence);
    }
};

void collection() {
    // The kart at the route position takes the box when it arrives, not the one at the marker.
    Race race;
    race.frame.racers[0].pose[3] = 2000;
    race.frame.racers[1].pose[3] = -3000;
    const auto before = race.random.state;
    for (unsigned t = 0; t < 30; ++t) race.step(false);
    check(race.random.state == before && race.items->boxes()[0].active, "box motion draws nothing before GO");
    unsigned taken = 0, roulettes = 0;
    float x = 0;
    for (unsigned t = 1; t <= 200; ++t) {
        const bool was = race.items->boxes()[0].active;
        race.step();
        if (was && !race.items->boxes()[0].active) taken = t, ++roulettes, x = race.items->boxes()[0].center.x;
    }
    check(taken && roulettes == 1 && x > 1600 && x < 2400, "moving box taken where it is");
    check(race.items->roulette(0).spinning || race.items->held(0).item == Item::banana, "one award for the taker");
    check(!race.items->roulette(1).spinning && race.items->held(1).item == Item::none, "nothing at the marker");

    // Time Trials: no box motion, hidden, no draws.
    Race trial({.boxes = false});
    trial.frame.racers[0].pose[3] = 0;
    const auto start = trial.items->boxes()[0].center;
    const auto state = trial.random.state;
    for (unsigned t = 0; t < 300; ++t) trial.step();
    check(near(trial.items->boxes()[0].center, start, 0) && !trial.items->view().boxes[0].visible &&
              trial.random.state == state,
          "time trial boxes off");
}

void presence() {
    // Every box of a launcher carries its GOBJ row, so enable.cobj decides per racer which of
    // them it may take, and the camera racer's standing decides whether they are drawn.
    CourseRoute route;
    route.stage.laps = 3;
    route.checkpoints.resize(16);
    route.objectRoutes.push_back(makeRoute({{0, 0, 0}, {600, 0, 0}}, false));
    route.objects.push_back(object(101, 0xffff, {}));
    auto hidden = object(212, 0, {10, 0, 0, 0, 1, 1, 3, 0});
    hidden.presence = 1 | 1 << 3 | 1 << 6 | 1 << 9;  // the second lap only
    route.objects.push_back(hidden);
    const auto slots = itemBoxSlots(route);
    native::Archive marker;
    marker["enable.cobj"] = {};
    const native::course::ObjectConditions rules(route, marker);
    const std::array<native::course::RaceStanding, 2> standings{{{1, 0, 1}, {2, 0, 2}}};
    const auto seen = rules.presence(standings, 3, 0);
    bool scoped = slots.size() == 4;
    for (const auto& slot : slots)
        scoped = scoped && (slot.row == 0 || (!seen.collides(slot.row, 0) && seen.collides(slot.row, 1)));
    check(scoped, "launcher children share their row's presence");
    check(seen.drawn(0) && !seen.drawn(1) && rules.presence(standings, 3, 1).drawn(1), "drawn by the camera racer");

    // Two karts on a plain box whose row only the second racer sees: only that one takes it.
    Race race;
    race.route.stage.laps = 3;
    race.route.checkpoints.resize(16);
    race.route.objects[0].presence = hidden.presence;
    const native::course::ObjectConditions boxRules(race.route, marker);
    const auto scope = boxRules.presence(standings, 3, 0);
    race.frame.racers[0].pose[3] = race.frame.racers[1].pose[3] = 2000;
    for (unsigned t = 1; t <= 200; ++t) race.step(true, scope);
    check(!race.items->roulette(0).spinning && race.items->held(0).item == Item::none, "a hidden row is not taken");
    check(race.items->roulette(1).spinning || race.items->held(1).item == Item::banana, "the seeing racer takes it");
}

void unusual() {
    // Degenerate routes and settings stay finite. A straight route takes its position before
    // the segment step, so a box may overshoot a point by up to one step, as in the original;
    // a negative speed walks back past the start without bound, also as there.
    const std::vector<std::vector<Vec3>> shapes{
        {{0, 0, 0}, {0, 0, 0}},
        {{0, 0, 0}, {100, 0, 0}},
        {{0, 0, 0}, {100, 0, 0}, {100, 0, 0}, {100, 0, 100}},
        {{0, 0, 0}, {100, 0, 0}, {0, 0, 0}},
    };
    for (const auto& shape : shapes)
        for (const bool smooth : {false, true})
            for (const bool cyclic : {false, true})
                for (const float speed : {0.f, -30.f, 30.f, 5000.f}) {
                    BoxRail rail(makeRoute(shape, cyclic, smooth), speed);
                    rail.easeSpeeds();
                    bool ok = std::isfinite(rail.length());
                    const float reach = speed < 0 && !smooth ? INFINITY : 200 + std::abs(speed);
                    for (unsigned i = 0; i < 300; ++i) {
                        rail.advance();
                        const auto p = rail.position();
                        ok = ok && finite(p) && std::abs(p.x) < reach && std::abs(p.z) < reach;
                    }
                    check(ok, "degenerate rail " + std::to_string(shape.size()) + (smooth ? " smooth" : " straight") +
                                  (cyclic ? " loop " : " open ") + std::to_string(speed));
                }

    Course c;
    c.route.objectRoutes.push_back(makeRoute({{0, 0, 0}, {100, 0, 0}, {100, 0, 0}}, false));
    c.route.objects.push_back(object(238, 0, {0, 0, 0, 0, 0, 0, 0, 0}, {7, 7, 7}));
    c.route.objects.push_back(object(238, 0, {-90, 0, 0, 0, -5, 0, 0, 0}));
    c.route.objects.push_back(object(212, 0, {30, 0, 0, 0, 0, 0, 3, 0}));
    c.route.objects.push_back(object(213, 0, {30, 0, 0, 0, -1, -4, 300, 0}));
    c.route.objects.push_back(object(201, 0, {-40, 0, 0, 0, 32767, 0, 0, 0}));
    ItemBoxes boxes(c.route, c.flow);
    check(boxes.boxes().size() == 1 + 1 + 3 + 300 + 1, "unusual box count");
    bool ok = true;
    unsigned shown = 0;
    for (unsigned t = 0; t < 600; ++t) {
        boxes.update();
        for (const auto& b : boxes.boxes()) {
            ok = ok && finite(b.center);
            shown += b.view().visible && b.id == 212;
        }
    }
    check(ok, "unusual boxes stay finite");
    // A zero period holds the 238 still at its route start; a zero repeat launches every update.
    check(near(boxes.boxes()[0].center, {0, 180, 0}), "238 with a zero period");
    check(shown > 0, "212 repeating every update");
}

}  // namespace

int main() {
    rails();
    pathBox();
    launchedBoxes();
    waveBox();
    groundBox();
    order();
    collection();
    presence();
    unusual();
    std::printf(failures ? "%d failures\n" : "PASS\n", failures);
    return failures ? 1 : 0;
}
