// Isolated checks of every item kind on a real course: check_item_effects [FILES]
// Without FILES only the self-contained KartAction cases run. FILES is the extracted disc's
// files directory. The fixture places still karts along Luigi
// Circuit's item route, hands out one item through ItemRules, presses and steps RaceItems, and
// checks the objects, hits, statuses and the drive each kart would take into its next update.
// It also checks that effects take no numbers from the race stream and that Time Trial rules
// stay mushroom only.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <utility>

#include "archive.hpp"
#include "course_physics.hpp"
#include "race_frame.hpp"
#include "race_items.hpp"
#include "rank_manager.hpp"

using namespace native;
using namespace native::race;

namespace {

int failures = 0;
void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        std::printf("FAIL %s\n", what.c_str());
    }
}

struct Course {
    Archive common, course;
    CourseRoute route;
    course::CoursePhysics physics;
    Vec3 start{}, forward{0, 0, 1};

    explicit Course(const std::filesystem::path& files)
        : common(loadArchive(files / "Race/Common.szs")),
          course(loadArchive(files / "Race/Course/beginner_course.szs")),
          route(readRoute(course.at("course.kmp"))),
          physics(course.at("course.kcl")) {
        // The longest straight between two consecutive item points.
        float best = 0;
        for (std::size_t i = 0; i + 1 < route.itemPoints.size(); ++i) {
            const Vec3 a = route.itemPoints[i].position, b = route.itemPoints[i + 1].position;
            if (const float d = length(b - a); d > best)
                best = d, start = a, forward = normalized(Vec3{b.x - a.x, 0, b.z - a.z});
        }
    }
    const std::vector<std::uint8_t>& flow() const {
        return course.contains("ObjFlow.bin") ? course.at("ObjFlow.bin") : common.at("ObjFlow.bin");
    }
};

// A kart standing on the road: ahead along the straight, beside it to the right.
void place(RacerPose& racer, const Course& c, float ahead, float side, unsigned place) {
    const Vec3 up{0, 1, 0};
    const Vec3 right = cross(up, c.forward);
    Vec3 at = c.start + c.forward * ahead + right * side;
    // The road below: the first probe from above that touches a floor.
    for (float drop = 0; drop < 3000; drop += 100) {
        const course::Position3 probe{at.x, at.y + 500 - drop, at.z};
        const auto ground = c.physics.sphere(probe, probe, 150, course::CoursePhysics::floorMask);
        if (ground && ground.floorDepth > 0) {
            at.y = probe[1] - 150 + ground.floorNormal[1] * ground.floorDepth + 20;
            break;
        }
    }
    racer.pose = {right.x, up.x, c.forward.x, at.x, right.y, up.y, c.forward.y, at.y,
                  right.z, up.z, c.forward.z, at.z};
    racer.state.position = {at.x, at.y, at.z};
    racer.state.forward = {c.forward.x, c.forward.y, c.forward.z};
    racer.entry.vehicleId = 1;
    racer.place = place;
    racer.grounded = true;
}

struct Fixture {
    const Course& c;
    RaceItems items;
    RaceFrame frame{};
    cpu::Random random{0x1234};
    std::array<ItemControl, 12> controls{};
    unsigned active = 0xfff;
    KartTick karts{};

    Fixture(const Course& course, ItemRules rules, std::span<const std::uint8_t> driverBrres = {})
        : c(course),
          items(course.route, course.common.at("ItemSlot.bin"), course.flow(), false, rules,
                course.common.at("kartParam.bin"), driverBrres) {
        items.useCourse(course.physics);
        rules.boxes = false;
        frame.racerCount = 12;
        // Racer 0 is fourth, three karts ahead, the rest behind and off to the side.
        place(frame.racers[0], c, 0, 0, 4);
        place(frame.racers[1], c, 1300, 0, 3);
        place(frame.racers[2], c, 2400, 400, 2);
        place(frame.racers[3], c, 3300, -300, 1);
        for (unsigned i = 4; i < 12; ++i)
            place(frame.racers[i], c, -1500.f - 400.f * float(i), (i % 2 ? 1 : -1) * 3000.f, i + 1);
    }
    unsigned step(bool button = false, float stick = 0) {
        controls[0] = {button, stick};
        return items.step(frame, active, controls, random, true, {}, karts);
    }
    // Press once, let go next update.
    unsigned tap(float stick = 0) {
        const unsigned used = step(true, stick);
        step(false, stick);
        return used;
    }
    void run(unsigned ticks) {
        for (unsigned t = 0; t < ticks; ++t) step();
    }
    bool hit(ItemObject kind, unsigned victim, int actionId) const {
        for (const auto& h : items.hits())
            if (h.kind == kind && h.victim == victim && h.action == actionId) return true;
        return false;
    }
};

ItemRules holding(Item item, unsigned racer = 0) {
    ItemRules rules;
    rules.boxes = false;
    rules.held[racer] = item;
    return rules;
}

std::string name(const char* item, const char* what) { return std::string(item) + ": " + what; }

void shells(const Course& c) {
    {
        Fixture f(c, holding(Item::greenShell));
        f.step(true);
        check(f.items.things().size() == 1 && f.items.things()[0].state == RaceItems::Thing::State::trailing,
              "green: a press equips one trailing shell");
        check(f.items.held(0).item == Item::greenShell, "green: still shown while trailing");
        f.step(false);
        check(f.items.things().size() == 1 && f.items.things()[0].state == RaceItems::Thing::State::moving,
              "green: letting go throws it");
        check(f.items.held(0).item == Item::none, "green: inventory empty after the throw");
        f.run(60);
        check(f.hit(ItemObject::greenShell, 1, action::shellHit), "green: hits the kart ahead with action 2");
        check(f.items.things().empty(), "green: breaks on the hit");
        check(f.items.status(1).action.active(), "green: victim reacts");
        const auto& d = f.items.drive(1);
        check(d.action.locked, "green: victim loses control");
        unsigned left = f.items.status(1).action.frame();
        while (f.items.status(1).action.active() && left < 200) f.step(), ++left;
        check(left >= 99 && left <= 101, "green: hop and flip lasts 100 updates, " + std::to_string(left));
    }
    {
        Fixture f(c, holding(Item::greenShell));
        // Thrown backward with the stick held down: the kart ahead is safe.
        f.step(true, -1);
        f.step(false, -1);
        f.run(80);
        check(!f.hit(ItemObject::greenShell, 1, action::shellHit), "green backward: misses the kart ahead");
    }
    {
        Fixture f(c, holding(Item::redShell));
        // The target one place ahead sits off the line.
        place(f.frame.racers[1], c, 1600, 350, 3);
        f.tap();
        check(!f.items.things().empty() && f.items.things()[0].target == 1, "red: aims at the racer one place ahead");
        f.run(80);
        check(f.hit(ItemObject::redShell, 1, action::shellHit), "red: homes onto its target");
    }
    {
        Fixture f(c, holding(Item::blueShell));
        f.tap();
        check(!f.items.things().empty() && f.items.things()[0].kind == ItemObject::blueShell, "blue: flies");
        f.run(120);
        check(f.hit(ItemObject::blueShell, 3, action::explosion), "blue: blasts the leader");
        check(!f.hit(ItemObject::blueShell, 0, action::explosion), "blue: the thrower is outside the blast");
    }
    for (const Item triple : {Item::tripleGreen, Item::tripleRed}) {
        const char* label = triple == Item::tripleGreen ? "triple green" : "triple red";
        Fixture f(c, holding(triple));
        f.tap();
        check(f.items.things().size() == 3 &&
                  f.items.things()[0].state == RaceItems::Thing::State::orbiting,
              name(label, "one press sets three orbiting"));
        const Vec3 first = f.items.things()[0].position;
        f.step();
        check(length(f.items.things()[0].position - first) > 1, name(label, "they circle the kart"));
        check(f.items.held(0).count == 3, name(label, "count 3 while orbiting"));
        f.tap();
        check(f.items.held(0).count == 2, name(label, "each press throws one"));
        f.tap();
        f.tap();
        check(f.items.held(0).item == Item::none, name(label, "empty after three"));
        f.run(80);
        check(f.hit(triple == Item::tripleGreen ? ItemObject::greenShell : ItemObject::redShell, 1, action::shellHit),
              name(label, "a thrown shell hits"));
    }
}

void stillItems(const Course& c) {
    {
        Fixture f(c, holding(Item::banana));
        f.tap();
        f.run(20);
        check(!f.items.things().empty() && f.items.things()[0].state == RaceItems::Thing::State::resting,
              "banana: dropped behind and resting");
        check(f.items.hits().empty(), "banana: the owner's grace keeps it from its thrower");
        // A kart drives over it.
        const Vec3 at = f.items.things()[0].position;
        auto& racer = f.frame.racers[5];
        racer.pose[3] = at.x, racer.pose[7] = at.y, racer.pose[11] = at.z;
        f.step();
        check(f.hit(ItemObject::banana, 5, action::spin), "banana: spins the kart that touches it");
        unsigned left = 0;
        while (f.items.status(5).action.active() && left < 200) f.step(), ++left;
        check(left > 20 && left < 80, "banana: one turn, " + std::to_string(left) + " updates");
    }
    {
        Fixture f(c, holding(Item::banana));
        f.tap(1);
        f.run(30);
        const auto& b = f.items.things();
        check(!b.empty() && dot(b[0].position - c.start, c.forward) > 300, "banana forward: thrown ahead");
    }
    {
        Fixture f(c, holding(Item::fakeBox));
        f.tap();
        f.run(20);
        const Vec3 at = f.items.things().empty() ? Vec3{} : f.items.things()[0].position;
        auto& racer = f.frame.racers[6];
        racer.pose[3] = at.x, racer.pose[7] = at.y, racer.pose[11] = at.z;
        f.step();
        check(f.hit(ItemObject::fakeBox, 6, action::shellHit), "fake box: knocks the kart that takes it");
    }
    {
        Fixture f(c, holding(Item::tripleBanana));
        f.tap();
        check(f.items.things().size() == 3 && f.items.things()[2].state == RaceItems::Thing::State::trailing,
              "triple banana: three trail in a line");
        f.step();
        check(f.items.things()[2].slot == 2, "triple banana: chain order");
        f.tap();
        f.tap();
        f.tap();
        f.run(10);
        check(f.items.held(0).item == Item::none && f.items.things().size() == 3, "triple banana: all three dropped");
    }
    {
        Fixture f(c, holding(Item::bomb));
        f.tap(1);
        unsigned t = 0;
        while ((f.items.things().empty() || f.items.things()[0].state != RaceItems::Thing::State::resting) && t++ < 100)
            f.step();
        check(!f.items.things().empty() && dot(f.items.things()[0].position - c.start, c.forward) > 500,
              "bomb: thrown ahead and resting");
        // A kart a little way from it when the fuse runs out.
        const Vec3 at = f.items.things().empty() ? Vec3{} : f.items.things()[0].position;
        auto& racer = f.frame.racers[5];
        racer.pose[3] = at.x + 400, racer.pose[7] = at.y, racer.pose[11] = at.z;
        bool blasted = false;
        for (t = 0; t < 200 && !blasted; ++t) {
            f.step();
            blasted = f.hit(ItemObject::bomb, 5, action::explosion);
        }
        check(blasted, "bomb: its fuse blasts a kart nearby");
        check(!f.hit(ItemObject::bomb, 0, action::explosion), "bomb: the thrower is out of range");
    }
    {
        // Touching a resting bomb sets it off at once.
        Fixture f(c, holding(Item::bomb));
        f.tap();
        f.run(30);
        const Vec3 at = f.items.things().empty() ? Vec3{} : f.items.things()[0].position;
        auto& racer = f.frame.racers[6];
        racer.pose[3] = at.x, racer.pose[7] = at.y, racer.pose[11] = at.z;
        f.step();
        check(f.hit(ItemObject::bomb, 6, action::explosion), "bomb: contact sets it off");
    }
}

void instants(const Course& c) {
    {
        Fixture f(c, holding(Item::mushroom));
        check(f.tap() == 1, "mushroom: boosts");
        check(f.items.held(0).item == Item::none, "mushroom: spent");
    }
    {
        Fixture f(c, holding(Item::tripleMushroom));
        unsigned boosts = 0;
        for (unsigned i = 0; i < 4; ++i) boosts += f.tap();
        check(boosts == 3, "triple mushroom: three boosts");
    }
    {
        Fixture f(c, holding(Item::goldenMushroom));
        unsigned boosts = 0;
        for (unsigned i = 0; i < 10; ++i) boosts += f.tap();
        check(boosts == 10, "golden: every press inside its window boosts");
        f.run(450);
        check(f.items.held(0).item == Item::none, "golden: gone when the window closes");
    }
    {
        Fixture f(c, holding(Item::star));
        f.tap();
        check(f.items.status(0).star == 449, "star: 450 updates, one already counted");
        check(f.items.drive(0).star && f.items.drive(0).ignoreSurface &&
                  f.items.drive(0).powered(),
              "star: no off-road, powered on moving roads");
        // It rams the kart next to it.
        place(f.frame.racers[1], c, 120, 0, 3);
        f.step();
        check(f.hit(ItemObject::star, 1, action::starRam), "star: ram starts action 3");
        f.run(450);
        check(!f.items.status(0).star, "star: expires");
    }
    {
        Fixture f(c, holding(Item::megaMushroom));
        f.tap();
        f.run(70);
        check(std::abs(f.items.status(0).megaScale - 2.2f) < .01f, "mega: grows to the vehicle's 2.2");
        check(f.items.drive(0).mega && f.items.drive(0).powered() &&
                  !f.items.drive(0).ignoreSurface,
              "mega: powered on moving roads");
        place(f.frame.racers[1], c, 200, 0, 3);
        f.step();
        check(f.hit(ItemObject::mega, 1, action::megaCrush), "mega: crushes a kart it touches");
        check(f.items.status(1).press.remaining > 400, "mega: the crushed kart stays pressed");
        f.run(400);
        check(!f.items.status(0).mega && f.items.status(0).megaScale == 1, "mega: shrinks back after 450");
    }
    {
        Fixture f(c, holding(Item::bulletBill));
        f.tap();
        check(f.items.drive(0).bullet && !f.items.drive(0).powered() && f.items.status(0).bullet,
              "bullet: autopilot, not powered");
        const Vec3 aim = f.items.drive(0).bulletTarget;
        check(dot(Vec3{aim.x - c.start.x, 0, aim.z - c.start.z}, c.forward) > 0, "bullet: aims ahead on the item route");
        place(f.frame.racers[1], c, 150, 0, 3);
        f.step();
        check(f.hit(ItemObject::bullet, 1, action::bulletRam), "bullet: rams with action 6");
        // Fourth of twelve never gains its place: past 480 updates it ends 71 updates later. The
        // use update and the two after it are rows already.
        unsigned rows = 3;
        for (f.step(); f.items.status(0).bullet && rows < 1000; f.step()) ++rows;
        check(rows == 552, "bullet: 552 rows from fourth place, " + std::to_string(rows));
    }
    {
        ItemRules rules = holding(Item::lightning);
        rules.held[2] = Item::star;
        rules.held[3] = Item::megaMushroom;
        Fixture f(c, rules);
        f.controls[2] = {true, 0};
        f.controls[3] = {true, 0};
        f.items.step(f.frame, f.active, f.controls, f.random, true);
        f.controls[2] = f.controls[3] = {};
        f.run(5);
        f.tap();
        check(f.hit(ItemObject::lightning, 1, action::lightning), "lightning: spins the others");
        check(f.items.status(9).shrink > 0 && f.items.status(1).shrink > f.items.status(9).shrink,
              "lightning: the leaders shrink longest");
        check(f.items.status(1).shrink + 1 == 600 + 72,
              "lightning: third place shrinks for 600 + 72, " + std::to_string(f.items.status(1).shrink));
        check(!f.items.status(2).shrink, "lightning: a star kart is safe");
        check(!f.items.status(3).mega && !f.items.status(3).shrink, "lightning: a mega kart only loses its size");
        check(!f.items.status(0).shrink, "lightning: never the user");
        f.run(40);
        check(f.items.drive(1).topFactor < .71f, "lightning: shrunk karts drive at 0.7");
    }
    {
        Fixture f(c, holding(Item::blooper));
        f.tap();
        check(f.items.status(1).ink + 2 == 450 && f.items.status(3).ink, "blooper: inks the racers ahead");
        check(!f.items.status(5).ink, "blooper: not those behind");
    }
    {
        Fixture f(c, holding(Item::pow));
        f.tap();
        f.frame.racers[2].grounded = false;
        f.run(70);
        check(f.hit(ItemObject::pow, 1, action::doubleSpin), "POW: spins the grounded racers ahead");
        check(!f.hit(ItemObject::pow, 2, action::doubleSpin), "POW: misses one in the air");
        check(!f.hit(ItemObject::pow, 5, action::doubleSpin), "POW: not those behind");
    }
    {
        Fixture f(c, holding(Item::thunderCloud));
        check(f.items.view().status[0].cloud, "cloud: forms over the kart");
        // Its sixth update is the first a bump can hand it over on.
        f.run(5);
        const std::array<KartContact, 1> bump{{{0, 1}}};
        f.karts.contacts = bump;
        f.step();
        f.karts.contacts = {};
        check(f.items.view().status[1].cloud && !f.items.view().status[0].cloud, "cloud: a bump passes it on");
        f.step();
        check(f.items.drive(1).powered() && f.items.drive(1).cloud && !f.items.drive(0).powered() &&
                  f.items.drive(1).ignoreSurface,
              "cloud: its holder is powered on moving roads");
        f.run(599);
        check(f.hit(ItemObject::cloud, 1, action::cloudStrike) && f.items.status(1).shrink > 0, "cloud: strikes its holder");
    }
}

void rules(const Course& c) {
    {
        // Effects take no numbers from the race stream.
        Fixture f(c, holding(Item::tripleGreen));
        f.frame.racers[1].pose[3] += 0;
        const auto before = f.random.state;
        f.tap();
        for (unsigned i = 0; i < 3; ++i) f.tap();
        f.run(200);
        check(f.random.state == before, "random: effects never draw");
    }
    {
        // Time Trial rules: only the mushrooms, no boxes, no objects, no effect on the ghost.
        ItemRules trial{.boxes = false, .tripleMushrooms = 3};
        Fixture f(c, trial);
        f.active = 3;
        f.controls[1] = {true, 0};
        unsigned boosts = f.items.step(f.frame, f.active, f.controls, f.random, true);
        f.controls[1] = {};
        check(boosts == 1 << 1, "trial: the ghost's press boosts");
        boosts = f.tap();
        check(boosts == 1, "trial: the player's press boosts");
        f.run(100);
        check(f.items.things().empty() && f.items.hits().empty(), "trial: no item objects or hits");
        check(!f.items.drive(1).action.locked && !f.items.drive(1).powered() && !f.items.drive(1).bullet, "trial: the ghost drives unchanged");
    }
    {
        // A heavy hit drops the inventory over 10 updates.
        ItemRules r = holding(Item::blueShell);
        r.held[3] = Item::tripleBanana;
        Fixture g(c, r);
        g.tap();
        unsigned guard = 0;
        while (!g.hit(ItemObject::blueShell, 3, action::explosion) && guard++ < 260) g.step();
        g.run(12);
        check(g.items.held(3).item == Item::none, "blast: the leader's bananas are shaken loose");
    }
    {
        // A respawn clears the trailing items, inventory and roulette.
        Fixture f(c, holding(Item::tripleBanana));
        f.tap();
        f.items.respawn(0);
        f.step();
        check(f.items.held(0).item == Item::none, "respawn: clears the inventory");
        for (const auto& t : f.items.things())
            check(t.state != RaceItems::Thing::State::trailing, "respawn: no object trails any more");
    }
    {
        // Before GO nothing moves and no drive applies.
        Fixture f(c, holding(Item::greenShell));
        f.controls[0] = {true, 0};
        f.items.step(f.frame, f.active, f.controls, f.random, false);
        check(f.items.things().empty() && f.items.held(0).item == Item::greenShell, "countdown: no use before GO");
    }
}

void actions() {
    // Action priorities (0x808B4C58): a spin cannot replace a shell hit, a blast can.
    KartAction a;
    check(a.start(action::shellHit), "action: starts");
    check(!a.start(action::spin), "action: lower priority refused");
    check(a.start(action::explosion), "action: higher priority replaces");
    {
        // Battles (0x805675DC, modes 3, 9 and 10) never replace a running action, and once the
        // stage ends start none. A refusal leaves the running action as it was.
        KartAction hit;
        check(hit.start(action::spin, 1, {}, false, ActionGate::battle), "battle action: an idle kart starts");
        hit.update(true);
        check(!hit.start(action::explosion, 1, {}, false, ActionGate::battle) &&
                  !hit.start(action::shellHit, 1, {}, false, ActionGate::battle) &&
                  !hit.start(action::spin, 1, {}, false, ActionGate::battle),
              "battle action: running, every replacement refused");
        check(hit.id() == action::spin && hit.frame() == 1, "battle action: the spin keeps its state");
        unsigned locked = 1;
        while (hit.active()) locked += hit.update(true).locked;
        KartAction alone;
        alone.start(action::spin);
        unsigned single = 0;
        while (alone.active()) single += alone.update(true).locked;
        check(locked == single, "battle action: locked only for the spin, " + std::to_string(locked));
        check(!hit.update(true).locked, "battle action: no lock after it ends");
        check(hit.start(action::shellHit, 1, {}, false, ActionGate::battle), "battle action: a new action after it ends");
        KartAction closed;
        check(!closed.start(action::explosion, 1, {}, false, ActionGate::closed) && !closed.active() &&
                  !closed.update(true).locked,
              "closed action: an idle kart starts nothing");
        check(hit.update(true).locked && !hit.start(action::explosion, 1, {}, false, ActionGate::closed),
              "closed action: refused while one runs");
        while (hit.active()) hit.update(true);
        check(!hit.start(action::spin, 1, {}, false, ActionGate::closed), "closed action: still refused after it ends");
        // The gate and a bike's hop go together: a battle bike's side swipe hops 45 and holds.
        KartAction bike;
        check(bike.start(action::sideSwipe, 1, {1, 0, 0}, true, ActionGate::battle) &&
                  bike.update(false).push.y == 45 && !bike.start(action::explosion, 1, {}, true, ActionGate::battle),
              "battle action: a bike swipe hops 45 and is not replaced");
        check(!KartAction{}.start(action::sideSwipe, 1, {1, 0, 0}, true, ActionGate::closed),
              "closed action: refuses a bike swipe");
    }
    KartAction spin;
    spin.start(action::spin);
    const auto first = spin.update(true);
    check(std::abs(first.speedScale - .98f * .98f) < 1e-6f, "action: start and per-update factors");
    float angle = first.spin;
    unsigned n = 1;
    while (spin.active()) angle = spin.update(true).spin, ++n;
    check(std::abs(angle - 360) < 1e-3f, "action: banana spin reaches 360");
    check(n > 30 && n < 60, "action: banana spin length " + std::to_string(n));
    // The thunder cloud's strike holds the kart for 72 updates (PAL drift/pal-shell 5089 to 5161).
    KartAction cloud;
    cloud.start(action::cloudStrike);
    unsigned locked = 0;
    while (cloud.active()) locked += cloud.update(true).locked;
    check(locked == 72, "action: cloud strike locks " + std::to_string(locked));
}

bool near(Vec3 a, Vec3 b, float tolerance = 1e-6f) { return length(a - b) <= tolerance; }

void swipeKnock() {
    // Without a push the side is world up, so the sign is always -1: the knock is minus the
    // horizontal perpendicular ey x speed, laid into the plane of the smoothed up.
    const Vec3 level{0, 1, 0};
    check(near(knockDirection({}, {0, 0, -66}, level), {1, 0, 0}), "knock: level, speed -z");
    check(near(knockDirection({}, {0, 0, 70}, level), {-1, 0, 0}), "knock: level, speed +z");
    check(near(knockDirection({}, {0, 0, -.5f}, level), {1, 0, 0}), "knock: only the speed's direction counts");
    // A vertical speed part leaves the horizontal perpendicular as it is.
    check(near(knockDirection({}, {-20, 5, 0}, level), {0, 0, -1}), "knock: speed with a vertical part");
    // Up tilted by a toward +z or +x: the knock keeps to the kart's plane and gains a vertical
    // part, (0, sin a, -cos a) for up (0, cos a, sin a) and speed -x, and (-cos a, sin a, 0) for
    // up (sin a, cos a, 0) and speed +z.
    const float s = .2f, c = std::sqrt(1 - s * s);
    const Vec3 tiltZ{0, c, s}, tiltX{s, c, 0};
    const Vec3 alongX = knockDirection({}, {-66, 0, 0}, tiltZ), alongZ = knockDirection({}, {0, 0, 66}, tiltX);
    check(near(alongX, {0, s, -c}, 1e-5f) && near(alongZ, {-c, s, 0}, 1e-5f), "knock: sloped up tilts the knock");
    check(std::abs(dot(alongZ, tiltX)) < 1e-6f && std::abs(length(alongZ) - 1) < 1e-6f, "knock: unit, in the plane");
    // Zero or vertical speed, or an up along the perpendicular, falls back to world up.
    check(near(knockDirection({}, {}, level), level), "knock: zero speed falls back to up");
    check(near(knockDirection({}, {0, -9, 0}, tiltX), level), "knock: vertical speed falls back to up");
    check(near(knockDirection({}, {0, 0, -66}, {-1, 0, 0}), level), "knock: up along the perpendicular");
    // A push picks the side (mode 2 with a contact push, as for rams).
    check(near(knockDirection({1, 0, 0}, {0, 0, -66}, level), {1, 0, 0}) &&
              near(knockDirection({-3, 0, 0}, {0, 0, -66}, level), {-1, 0, 0}),
          "knock: the push's side sets the sign");

    // Action 5 (0x80568FA4 -> 0x80568794 with 13, 40, 45): one push on the first update, 13 along
    // the knock (vertical part included) plus a hop of 40 for karts and 45 for bikes.
    const auto first = [](Vec3 knock, bool bike) {
        KartAction a;
        a.start(action::sideSwipe, 1, knock, bike);
        const auto one = a.update(false), two = a.update(false);
        return std::pair(one, two);
    };
    const Vec3 sloped = knockDirection({}, {-66, 0, 0}, tiltZ);
    const auto [kart, kartNext] = first(sloped, false);
    const auto [bike, bikeNext] = first(sloped, true);
    check(near(kart.push, Vec3{0, 40, 0} + sloped * 13, 1e-5f) && kart.began && !kart.replaceVertical,
          "swipe: kart push 13 * knock + hop 40");
    check(near(bike.push, Vec3{0, 45, 0} + sloped * 13, 1e-5f), "swipe: bike hop 45");
    check(kartNext.push.x == 0 && kartNext.push.y == 0 && kartNext.push.z == 0 && !kartNext.began &&
              bikeNext.push.y == 0,
          "swipe: the push is once");
    const auto [zero, zeroNext] = first(knockDirection({}, {}, level), false);
    check(near(zero.push, {0, 53, 0}), "swipe: zero speed knocks straight up");
    // Bikes keep the kart hop of actions without their own (the bullet ram's 30).
    KartAction ram;
    ram.start(action::bulletRam, 1, {1, 0, 0}, true);
    check(near(ram.update(false).push, {25, 30, 0}), "bullet ram: bike hop stays 30");
    // A running swipe or anything above it refuses a new swipe, which keeps its own push.
    KartAction running;
    running.start(action::sideSwipe, 1, {1, 0, 0});
    running.update(false);
    check(!running.start(action::sideSwipe, 1, {-1, 0, 0}, true), "swipe: a repeat is refused");
    check(running.update(false).push.y == 0, "swipe: a refused repeat adds no push");
    KartAction blast;
    blast.start(action::explosion);
    check(!blast.start(action::sideSwipe, 1, {1, 0, 0}), "swipe: refused under a blast");
    KartAction crush;
    crush.start(action::crush14);
    crush.update(true);
    check(crush.start(action::sideSwipe, 1, {1, 0, 0}) && near(crush.update(false).push, {13, 40, 0}),
          "swipe: replaces a crush and pushes on its first update");
}

void recovery(const Course& c) {
    // press_scale_up from Common driver.brres against the Y scale observed after a crush's
    // release on N64 Toad's Turnpike (neutral-check/traffic-scale.tsv, elapsed 270 onward).
    const auto curve = pressRecovery(c.common.at("driver.brres"));
    check(curve.size() == 41, "press_scale_up has 40 frames");
    const std::array<std::pair<unsigned, float>, 8> observed{{{0, .013638000003993511f},
                                                               {1, .06391767412424088f},
                                                               {12, .013638000003993511f},
                                                               {13, .3455886244773865f},
                                                               {20, 1.6128020286560059f},
                                                               {27, .6968499422073364f},
                                                               {37, 1.0162330865859985f},
                                                               {38, .9999891519546509f}}};
    float worst = 0;
    for (const auto& [frame, y] : observed)
        if (frame < curve.size()) worst = std::max(worst, std::abs(curve[frame] - y));
    check(worst <= 2e-7f, "press_scale_up matches the observed recovery, worst " + std::to_string(worst));
}

// A mega crush with press_scale_up: through the press and the whole recovery, overshoot included,
// each drive is the press the next view shows, and the travel scale is the larger of Y and the
// vehicle's shrunk scale 0.5 (kartParam +0x188).
void pressDrive(const Course& c) {
    Fixture f(c, holding(Item::megaMushroom), c.common.at("driver.brres"));
    f.tap();
    f.run(70);
    place(f.frame.racers[1], c, 200, 0, 3);
    unsigned guard = 0;
    while (!f.items.status(1).press.active() && guard++ < 10) f.step();
    check(f.items.status(1).press.active() && f.items.view().status[1].pressY == 1 &&
              f.items.drive(1).pressY == .8f,
          "press drive: the hit update shows 1 and drives 0.8");
    place(f.frame.racers[1], c, -2300, 3000, 3);  // out of the mega kart's reach
    bool coherent = true, travel = true;
    float highest = 0, last = 0;
    for (unsigned t = 0; t < 560; ++t) {
        const auto drive = f.items.drive(1);
        f.step();
        last = f.items.view().status[1].pressY;
        coherent = coherent && last == drive.pressY;
        travel = travel && drive.travelScale == std::max(drive.pressY, .5f);
        highest = std::max(highest, last);
    }
    check(coherent, "press drive: each drive is the next view's press");
    check(travel, "press drive: the travel scale is the larger of Y and 0.5");
    check(std::abs(highest - 1.6128020f) < 1e-6f, "press drive: the recovery overshoots to 1.6128");
    check(std::abs(last - .99998915f) < 1e-6f && f.items.drive(1).pressY == last,
          "press drive: the recovery keeps its last value");
}

}  // namespace

int main(int argc, char** argv) {
    actions();
    swipeKnock();
    if (argc >= 2) {
        const Course course(argv[1]);
        recovery(course);
        pressDrive(course);
        shells(course);
        stillItems(course);
        instants(course);
        rules(course);
    }
    std::printf(failures ? "%d FAILED\n" : argc >= 2 ? "PASS\n" : "PASS (no FILES, course cases skipped)\n", failures);
    return failures ? 1 : 0;
}
