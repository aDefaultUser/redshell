// Checks of what an accepted damage reaction (KartAction) and the special drive states (Star,
// Mega, Thunder Cloud, Bullet Bill) do to a driver. The loop calls them in RaceScene's order: the driver
// update, then the item step, whose first step of a new action reaches the driver through setItems. Without arguments only the KartAction and trick cases run;
// given the extracted disc's files directory, real karts and a bike drive a synthetic floor.
#include <bit>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

#include "archive.hpp"
#include "course_physics.hpp"
#include "driver.hpp"
#include "item_effects.hpp"
#include "trick.hpp"

namespace {
using namespace native;
using course::Driver;
using course::DriverInput;
using course::Position3;
using race::KartAction;
using Bytes = std::vector<std::uint8_t>;
namespace action = race::action;

int failures = 0;
void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        std::cerr << "FAIL " << what << "\n";
    }
}

// ---------------------------------------------------------------- without files

// The first update of every accepted action says so, also for a replacement of higher priority
// and a new action after the last one ended. Only zero start factors end the drift at once.
void actionBegins() {
    KartAction a;
    check(!a.update(true).began, "no action, no start");
    check(a.start(action::spin), "a spin starts");
    const auto first = a.update(true);
    check(first.began && first.locked && !first.endsDrift, "a spin's first update begins, keeping the drift");
    check(!a.update(true).began, "its second update does not begin again");
    check(!a.start(action::spin), "an equal priority action is refused");
    check(!a.update(true).began, "a refused action begins nothing");
    check(a.start(action::starRam), "a star ram replaces the spin");
    const auto ram = a.update(true);
    check(ram.began && ram.endsDrift && ram.speedScale == 0, "the replacement begins and, starting at 0, ends the drift");
    KartAction shell;
    shell.start(action::shellHit);
    check(!shell.update(true).endsDrift, "a shell hit starts at 0.96 and keeps the drift");
    KartAction spin;
    spin.start(action::spin);
    while (spin.update(true).locked) {}
    check(!spin.active() && spin.start(action::spin) && spin.update(true).began, "a new spin after the last begins");
}

// Only the crush actions 12, 13, 14 and 16 share update 0x80569A1C, which clamps the rising
// external velocity on every update it runs, the last one (frame > duration) included. Nothing
// clamps after the action ends or once an action of higher priority replaced it.
void crushClamp() {
    for (int id = 0; id < action::count; ++id) {
        KartAction a;
        a.start(id);
        unsigned updates = 0, clamped = 0;
        bool last = false;
        while (a.active() && updates < 1000) {
            last = a.update(true).noRise;
            clamped += last;
            ++updates;
        }
        const bool crush = id == 12 || id == 13 || id == 14 || id == 16;
        const std::string name = "action " + std::to_string(id);
        check(!a.active() && clamped == (crush ? updates : 0u) && last == crush,
              name + " clamps " + std::to_string(clamped) + " of " + std::to_string(updates) + " updates");
        check(!a.update(true).noRise, name + ": no clamp after the end");
    }
    // The crush updates are their durations (0x80569774, 0x80569818, 0x80569978, 0x805698BC) + 1.
    constexpr int crushes[]{12, 13, 14, 16};
    constexpr unsigned updates[]{91, 21, 31, 161};
    for (unsigned i = 0; i < 4; ++i) {
        KartAction a;
        a.start(crushes[i]);
        unsigned n = 0;
        while (a.active()) n += a.update(false).noRise;
        check(n == updates[i], "crush " + std::to_string(crushes[i]) + " clamps " + std::to_string(n) + " updates");
    }
    KartAction replaced;
    replaced.start(action::crush14);
    replaced.update(true);
    check(replaced.update(true).noRise && replaced.start(action::sideSwipe, 1, {1, 0, 0}),
          "a side swipe replaces a running crush");
    bool clamped = false;
    while (replaced.active()) clamped = replaced.update(true).noRise || clamped;
    check(!clamped, "the replacing swipe never clamps");
}

// 0x80575B38 masks the trick input and window with status +8 bit 0, so a direction buffered
// before the hit cannot request a trick during it, and 0x805766B8 ends a running trick.
void trickDamage() {
    using course::Trick;
    const Trick::Air ground{0, 0, true, false, false};
    auto flight = [](bool damaged) { return Trick::Air{3, 0, false, false, false, damaged}; };
    Trick hurt;
    hurt.update(1, {0, 0, true, false, false, true});
    check(hurt.buffered() == 0, "no direction is buffered while damaged");
    Trick buffered;
    buffered.update(1, ground);
    check(buffered.buffered() > 0, "a direction is buffered");
    buffered.update(0, flight(true));
    check(!buffered.tryStart(1, 0), "a buffered direction requests no trick while damaged");
    Trick clean;
    clean.update(1, ground);
    clean.update(0, flight(false));
    check(clean.tryStart(1, 0) && clean.started(), "the same flight undamaged starts a trick");
    for (unsigned i = 0; i < 3; ++i) clean.update(0, flight(true));
    const auto settle = clean.end();
    check(!clean.started() && settle.has_value(), "the reaction ends the trick with its spin to settle");
    check(!clean.contact(true, false).boost, "the ended trick lands without a boost");
}

// ---------------------------------------------------------------- with files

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

// One upward triangle (0,0,0), (30000,0,0), (0,0,30000) with the given attribute in a single
// 32768 cell from -1000, as in check_rescue with longer legs.
Bytes floorKcl(std::uint16_t attribute) {
    Bytes b(0x200);
    Writer w{b};
    const std::size_t vertices = 0x40, normals = 0x4c, prisms = 0x7c, tree = 0x8c;
    w.u32(0, vertices), w.u32(4, normals), w.u32(8, prisms - 0x10), w.u32(12, tree);
    w.f32(16, 300);
    for (unsigned i = 0; i < 3; ++i) w.f32(20 + 4 * i, -1000), w.u32(32 + 4 * i, 0xffff8000u);
    w.u32(44, 15), w.u32(48, 0), w.u32(52, 0);
    w.vec(vertices, {0, 0, 0});
    const float s = 0.70710678f;
    const Position3 n[4] = {{0, 1, 0}, {0, 0, -1}, {-1, 0, 0}, {s, 0, s}};
    for (unsigned k = 0; k < 4; ++k) w.vec(normals + 12 * k, n[k]);
    w.f32(prisms, 30000 * s);
    w.u16(prisms + 4, 0), w.u16(prisms + 6, 0), w.u16(prisms + 8, 1), w.u16(prisms + 10, 2), w.u16(prisms + 12, 3);
    w.u16(prisms + 14, attribute);
    w.u32(tree, 0x80000004u);
    w.u16(tree + 6, 1), w.u16(tree + 8, 0);
    b.resize(tree + 16);
    return b;
}

struct Assets {
    Archive common;
    explicit Assets(const std::filesystem::path& files) : common(loadArchive(files / "Race/Common.szs")) {}
};

// One manual vehicle on the floor, heading +z from near the right angle.
struct Kart {
    Bytes kcl;
    course::CoursePhysics physics;
    course::KartGeometry geometry;
    course::DriverStats stats;
    Driver driver;
    bool cpu{};
    KartAction action;
    race::ItemDrive effects{};  // the status part of every item step's drive

    Kart(const Assets& assets, unsigned vehicle, std::uint16_t attribute = 0, bool cpuDriven = false)
        : kcl(floorKcl(attribute)),
          physics(kcl),
          geometry(assets.common.at(std::string(course::vehicleBsp(vehicle))),
                   assets.common.at("bikePartsDispParam.bin"), vehicle, assets.common.at("kartParam.bin")),
          stats(assets.common.at("kartParam.bin"), assets.common.at("driverParam.bin"), vehicle, 4, {}, 0, false),
          driver(physics, geometry, stats, {1500, 100, 600}, {0, 0, 0}),
          cpu(cpuDriven) {
        for (unsigned i = 0; i < 40; ++i) driver.advance({.racing = true});
    }

    DriverInput input(bool accelerate, float steering = 0, bool drift = false, std::uint8_t trick = 0) const {
        DriverInput in{.accelerate = accelerate, .steering = steering, .racing = true, .drift = drift, .trick = trick};
        if (cpu) in.cpu = course::CpuInput{};
        return in;
    }
    // One update, then the item step: the running action's next step, or none.
    const course::DriverState& step(const DriverInput& in) {
        driver.advance(in);
        items();
        return driver.state();
    }
    void items() {
        race::ItemDrive drive = effects;
        drive.action = action.update(driver.grounded());
        driver.setItems(drive);
    }
    // A hit in this update's item step.
    void hit(int id) {
        check(action.start(id), "the action is accepted");
        items();
    }
};

// Straight to drift speed, then a hop to the left held into a drift, steering into it. The
// charge passes 270 at 5 an update.
bool chargeDrift(Kart& kart) {
    for (unsigned i = 0; i < 170; ++i) kart.step(kart.input(true));
    kart.step(kart.input(true, -1, true));
    for (unsigned i = 0; i < 70; ++i) kart.step(kart.input(true, -1, true));
    return kart.driver.state().drifting && kart.driver.grounded();
}

// Releasing a charged drift boosts in slot 0; a hit, a fall or a bullet refuses it.
void chargedDrift(const Assets& assets, bool cpu) {
    const std::string who = cpu ? "CPU: " : "player: ";
    {
        Kart kart(assets, 14, 0, cpu);
        check(chargeDrift(kart), who + "the kart drifts on the floor");
        const auto& released = kart.step(kart.input(true));
        check(!released.drifting && released.boosting && released.boostSlot == 0, who + "a release boosts");
    }
    {
        Kart kart(assets, 14, 0, cpu);
        chargeDrift(kart);
        kart.hit(action::spin);
        check(kart.driver.state().drifting, who + "a spin's onset keeps the drift");
        const auto& locked = kart.step(kart.input(true, -1, true));
        check(!locked.drifting && !locked.boosting, who + "the drift ends under the spin without a mini-turbo");
        bool boosted = false;
        while (kart.action.active()) boosted = kart.step(kart.input(true, -1, true)).boosting || boosted;
        check(!boosted, who + "no boost during the spin");
    }
    {
        Kart kart(assets, 14, 0, cpu);
        chargeDrift(kart);
        kart.hit(action::starRam);
        check(!kart.driver.state().drifting, who + "a zero start factor ends the drift at its onset");
        check(!kart.step(kart.input(true)).boosting, who + "and leaves no mini-turbo");
    }
    {
        Kart kart(assets, 14, 0, cpu);
        chargeDrift(kart);
        kart.driver.startFall();
        check(!kart.step(kart.input(true)).boosting, who + "a fall refuses the mini-turbo");
    }
    {
        Kart kart(assets, 14, 0, cpu);
        chargeDrift(kart);
        race::ItemDrive bullet;
        bullet.bullet = true;
        kart.driver.setItems(bullet);
        kart.driver.advance(kart.input(true));
        kart.driver.setItems({});
        check(!kart.driver.advance(kart.input(true)).boosting, who + "a bullet refuses the mini-turbo");
    }
}

// A running mini-turbo, mushroom or panel boost ends at the onset. A panel floor gives none
// during the action and boosts again after it.
void boosts(const Assets& assets) {
    {
        Kart kart(assets, 14);
        chargeDrift(kart);
        check(kart.step(kart.input(true)).boosting, "a mini-turbo runs");
        kart.hit(action::spin);
        check(!kart.driver.state().boosting, "the hit ends the mini-turbo at its onset");
        check(!kart.step(kart.input(true)).boosting, "and it stays ended");
    }
    {
        Kart kart(assets, 14);
        for (unsigned i = 0; i < 30; ++i) kart.step(kart.input(true));
        kart.driver.itemBoost(90);
        check(kart.step(kart.input(true)).boostSlot == 2, "a mushroom boosts in slot 2");
        kart.hit(action::shellHit);
        check(!kart.driver.state().boosting, "the hit ends the mushroom boost");
        bool boosted = false;
        while (kart.action.active()) boosted = kart.step(kart.input(true)).boosting || boosted;
        check(!boosted, "the mushroom boost does not come back");
    }
    {
        Kart kart(assets, 14, 6);
        for (unsigned i = 0; i < 30; ++i) kart.step(kart.input(true));
        check(kart.driver.state().boosting && kart.driver.state().boostSlot == 2, "the panel floor boosts");
        kart.hit(action::spin);
        check(!kart.driver.state().boosting, "the hit ends the panel boost");
        bool boosted = false;
        while (kart.action.active()) boosted = kart.step(kart.input(true)).boosting || boosted;
        check(!boosted, "the panel gives no boost during the spin");
        // The action's last step still holds the next update.
        check(!kart.step(kart.input(true)).boosting && kart.step(kart.input(true)).boosting,
              "the panel boosts again after it");
    }
}

// A replacement of higher priority and a new action after the last reset the motion again; a
// refused one does not.
void reactivation(const Assets& assets) {
    Kart kart(assets, 14);
    for (unsigned i = 0; i < 30; ++i) kart.step(kart.input(true));
    kart.hit(action::spin);
    kart.step(kart.input(true));
    kart.driver.itemBoost(90);
    check(!kart.action.start(action::spin), "an equal action is refused");
    kart.items();
    check(kart.step(kart.input(true)).boosting, "a refused action keeps a boost given during the spin");
    kart.hit(action::doubleSpin);
    check(!kart.driver.state().boosting, "a higher priority replacement resets again");
    while (kart.action.active()) kart.step(kart.input(true));
    kart.driver.itemBoost(90);
    check(kart.step(kart.input(true)).boosting, "a boost after the action");
    kart.hit(action::spin);
    check(!kart.driver.state().boosting, "a new action after the last resets again");
}

// A manual bike's wheelie ends at the onset and cannot start during the action.
void wheelie(const Assets& assets) {
    Kart bike(assets, 22);
    for (unsigned i = 0; i < 60; ++i) bike.step(bike.input(true));
    check(bike.step(bike.input(true, 0, false, 1)).wheelie, "the bike raises a wheelie");
    for (unsigned i = 0; i < 5; ++i) bike.step(bike.input(true));
    bike.hit(action::spin);
    check(!bike.driver.state().wheelie, "the hit lowers the wheelie at its onset");
    bool raised = false;
    while (bike.action.active()) raised = bike.step(bike.input(true, 0, false, 1)).wheelie || raised;
    check(!raised, "no wheelie during the spin");
}

// While locked nothing a player or CPU sends steers the kart, the wheel filter included, and a
// drift held through the action is no fresh press after it.
void inputLock(const Assets& assets, bool cpu) {
    const std::string who = cpu ? "CPU: " : "player: ";
    auto run = [&](bool junk) {
        Kart kart(assets, 14, 0, cpu);
        auto steer = kart.input(true, 1);
        steer.wheel = true;
        for (unsigned i = 0; i < 40; ++i) kart.step(steer);
        kart.hit(action::spin);
        std::vector<course::Transform3> poses;
        while (kart.action.active()) {
            auto in = junk ? kart.input(true, 1, true, 1) : kart.input(false);
            in.wheel = in.brake = junk;
            in.vertical = junk ? 1.f : 0.f;
            if (junk && in.cpu) in.cpu->target = Position3{0, 0, 9000}, in.cpu->turn = .1f;
            kart.step(in);
            poses.push_back(kart.driver.pose());
        }
        return poses;
    };
    check(run(true) == run(false), who + "the spin ignores every control");

    Kart kart(assets, 14, 0, cpu);
    for (unsigned i = 0; i < 60; ++i) kart.step(kart.input(true));
    kart.hit(action::spin);
    while (kart.action.active()) kart.step(kart.input(true, 0, true));
    // The action's last step still holds the next update.
    check(!kart.step(kart.input(true, 0, true)).hopping && !kart.step(kart.input(true, 0, true)).hopping,
          who + "a drift held through the spin does not hop");
    kart.step(kart.input(true));
    check(kart.step(kart.input(true, 0, true)).hopping, who + "a fresh press after it hops");
}

// Star, Mega and a Thunder Cloud are no boost slots (0x8057AB68, 0x8057B9BC). Accelerating on the
// ground they gain 3 an update and keep the ordinary turn loss, and the soft limit is at least
// 105 for a Star and 95 for the others, by the shrink and the surface. A real boost's
// acceleration, factor and floor win over theirs.
void specialDrive(const Assets& assets) {
    race::ItemDrive star, mega, cloud;
    star.star = star.ignoreSurface = true;
    mega.mega = true;
    cloud.cloud = cloud.ignoreSurface = true;
    const auto drive = [&](const race::ItemDrive& effects, std::uint16_t attribute = 0, float steering = 0) {
        Kart kart(assets, 14, attribute);
        kart.effects = effects;
        kart.items();
        std::vector<float> speeds;
        // 200 updates stay on the floor at 105.
        for (unsigned i = 0; i < 200; ++i) speeds.push_back(kart.step(kart.input(true, steering)).speed);
        check(!kart.driver.state().boosting, "a special state alone does not boost");
        return speeds;
    };
    const course::DriverStats& stats = Kart(assets, 14).stats;
    check(stats.topSpeed < 95 && stats.starFloor == 105 && stats.megaFloor == 95, "vehicle 14 is slower than both floors");

    const auto plain = drive({}), starred = drive(star);
    bool even = true;
    for (unsigned i = 1; i < 20; ++i) even = even && std::abs(starred[i] - starred[i - 1] - 3) < 1e-4f;
    check(even && plain[10] != starred[10], "a Star accelerates by 3 from a standstill");
    check(starred.back() == 105 && plain.back() < 95, "a Star drives at its floor of 105");
    check(drive(mega).back() == 95, "Mega drives at its floor of 95");
    check(drive(star, 0, 1).back() < 104, "a turning Star still loses speed to the turn");
    cloud.topFactor = .7f;
    check(drive(cloud).back() == 95 * .7f, "a shrunk kart under a cloud drives at 95 times its shrink");

    // KCL type 3 off-road: the Star ignores the surface, Mega's floor scales with it.
    check(drive(star, 3).back() == 105, "off-road: the Star keeps 105");
    const float offroad = drive(mega, 3).back();
    check(offroad < 95 && offroad > drive({}, 3).back(), "off-road: Mega's floor scales with the surface");

    // A mushroom (slot 2) under a Star: 7 an update, its factor and floor 115.
    Kart boosted(assets, 14);
    boosted.effects = star;
    boosted.items();
    for (unsigned i = 0; i < 100; ++i) boosted.step(boosted.input(true));
    boosted.driver.itemBoost(90);
    const float before = boosted.driver.state().speed;
    const auto& state = boosted.step(boosted.input(true));
    check(state.boosting && state.boostSlot == 2 && state.speed == before + 7, "a mushroom's 7 wins over the Star's 3");
    for (unsigned i = 0; i < 40; ++i) boosted.step(boosted.input(true));
    check(boosted.driver.state().speed > 105, "and its factor lifts the Star's speed");

    // A shrunk CPU on a mushroom, its rubber band cap of 50 well under every floor: the panel's raw
    // 115 is the larger floor beside a Star's 105 or Mega's 95, and the shrink, engine factor and
    // surface scale it once.
    const auto shrunkBoost = [&](race::ItemDrive effects) {
        effects.topFactor = .7f;
        Kart kart(assets, 14, 0, true);
        kart.effects = effects;
        kart.items();
        auto in = kart.input(true);
        in.cpu->speedCap = 50;
        for (unsigned i = 0; i < 100; ++i) kart.step(in);
        kart.driver.itemBoost(150);
        for (unsigned i = 0; i < 120; ++i) kart.step(in);
        return kart.driver.state().speed;
    };
    const float shrunkFloor = stats.panelFloor * (.7f * stats.performance);
    check(shrunkBoost({}) == shrunkFloor, "a shrunk mushroom drives at the panel floor times the shrink");
    check(shrunkBoost(star) == shrunkFloor && shrunkBoost(mega) == shrunkFloor,
          "a Star or Mega under it keeps the panel floor, shrunk once");
}

// A bullet (0x805858AC, 0x8057B9BC) drives at 145 times the class scale and engine factor in no
// boost slot. Its start ends a running boost, a charged drift and a bike's wheelie, none of which
// comes back after it, and it takes no trick or wheelie input. Its end restores the regular hard
// speed limit at once (0x8059C118).
void bulletDrive(const Assets& assets) {
    race::ItemDrive bullet;
    bullet.bullet = bullet.ignoreSurface = true;
    bullet.bulletTarget = {1500, 0, 25000};
    const auto ride = [&](Kart& kart, unsigned updates, std::uint8_t trick = 0) {
        kart.effects = bullet;
        kart.items();
        bool exact = true, plain = true;
        for (unsigned i = 0; i < updates; ++i) {
            const auto& state = kart.step(kart.input(true, 0, false, trick));
            exact = exact && state.speed == 145;
            plain = plain && !state.boosting && !state.drifting && !state.wheelie;
        }
        kart.effects = {};
        kart.items();
        check(exact, "bullet: 145 on every update");
        check(plain, "bullet: no boost, drift or wheelie");
    };
    {
        Kart kart(assets, 14);
        for (unsigned i = 0; i < 30; ++i) kart.step(kart.input(true));
        kart.driver.itemBoost(90);
        check(kart.step(kart.input(true)).boostSlot == 2, "bullet: a mushroom runs before it");
        ride(kart, 40);
        const auto& after = kart.step(kart.input(true));
        check(!after.boosting && after.speed == 120, "bullet: the mushroom is gone after it, at the regular hard limit");
    }
    {
        Kart kart(assets, 14);
        chargeDrift(kart);
        ride(kart, 20);
        check(!kart.step(kart.input(true)).boosting, "bullet: the charged drift leaves no mini-turbo");
    }
    {
        Kart bike(assets, 22);
        for (unsigned i = 0; i < 60; ++i) bike.step(bike.input(true));
        check(bike.step(bike.input(true, 0, false, 1)).wheelie, "bullet: the bike raises a wheelie first");
        ride(bike, 40, 1);
    }
}

// Without any action the item handoff changes nothing.
void neutral(const Assets& assets) {
    Kart a(assets, 14), b(assets, 14);
    bool same = true;
    for (unsigned i = 0; i < 200; ++i) {
        const auto in = a.input(true, i > 60 ? -1.f : 0.f, i > 60);
        a.step(in);
        b.driver.advance(in);
        same = same && a.driver.pose() == b.driver.pose();
    }
    check(same, "setItems without an action leaves the driving unchanged");
}
}  // namespace

int main(int argc, char** argv) {
    actionBegins();
    crushClamp();
    trickDamage();
    if (argc >= 2) {
        const Assets assets(argv[1]);
        chargedDrift(assets, false);
        chargedDrift(assets, true);
        boosts(assets);
        reactivation(assets);
        wheelie(assets);
        inputLock(assets, false);
        inputLock(assets, true);
        neutral(assets);
        specialDrive(assets);
        bulletDrive(assets);
    }
    if (failures) {
        std::cerr << failures << " damage check(s) failed\n";
        return 1;
    }
    std::cout << "damage checks passed\n";
}
