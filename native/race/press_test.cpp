// Checks of a crush press on a kart's physics, on a synthetic vehicle and collision file: the
// pressed body query centers and the separate sweep starts of the next update, the pressed
// suspension cast and spring limit, a pressed driver against an unpressed twin through the press
// and its release, placements that drop a press the driver still holds, and the crush update's
// clamp of a rising external velocity.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include "course_physics.hpp"
#include "driver.hpp"
#include "dynamics.hpp"
#include "physics_math.hpp"
#include "suspension.hpp"

namespace {
using namespace native;
using course::Driver;
using course::Position3;
using course::math::dot;
using course::math::operator+;
using course::math::operator-;
using course::math::operator*;
using Bytes = std::vector<std::uint8_t>;

int failures = 0;
void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        std::cerr << "FAIL " << what << "\n";
    }
}

bool same(Position3 a, Position3 b) { return a == b; }
float gap(Position3 a, Position3 b) {
    return std::max({std::abs(a[0] - b[0]), std::abs(a[1] - b[1]), std::abs(a[2] - b[2])});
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

// One upward triangle (0,y,0), (4000,y,0), (0,y,4000) in a single 8192 cell from -1000, as in
// check_rescue.
Bytes floorKcl(float y) {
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
    w.u16(prisms + 14, 0);
    w.u32(tree, 0x80000004u);
    w.u16(tree + 6, 1), w.u16(tree + 8, 0);
    b.resize(tree + 16);
    return b;
}

// A four-wheel kart with its mounts 20 above the origin and a low rear body sphere that rests on
// the floor, so every update pushes the body.
Bytes vehicleBsp() {
    Bytes b(0x25c);
    Writer w{b};
    w.f32(0, 20);
    w.u16(4, 1), w.vec(8, {0, 40, 60}), w.f32(20, 40);
    w.u16(28, 1), w.vec(32, {0, 10, -40}), w.f32(44, 30);
    w.vec(0x184, {100, 60, 150});
    w.f32(0x19c, 1);
    for (unsigned axle = 0; axle < 2; ++axle) {
        const std::size_t at = 0x1a4 + axle * 0x2c;
        w.u16(at, 1);
        w.f32(at + 4, 1000), w.f32(at + 8, 100), w.f32(at + 12, 40);
        w.vec(at + 16, {60, 20, axle ? -80.f : 80.f});
        w.f32(at + 32, 15), w.f32(at + 36, 15);
    }
    return b;
}

Bytes parameterTable(bool kart) {
    Bytes b(4 + 396);
    Writer w{b};
    w.u32(0, 1);
    if (kart) w.f32(4 + 0x10, 1), w.f32(4 + 0x18, 80), w.f32(4 + 0x180, 1);
    return b;
}

// A turned and moved pose, row-major.
const course::Transform3 turned{0.8f, -0.36f, 0.48f, 1200, 0.6f, 0.48f, -0.64f, 300, 0, 0.8f, 0.6f, -700};

void bodyCenters() {
    const course::BodySphere sphere{{10, 40, -20}, 30, false};
    check(same(course::pressedCenter(sphere, 1), sphere.center) && same(course::sweptCenter(sphere, 1), sphere.center),
          "an unpressed sphere keeps its center");
    const float y = .3f;
    const auto now = course::pressedCenter(sphere, y), next = course::sweptCenter(sphere, y);
    check(now[0] == 10 && now[2] == -20 && next[0] == 10 && next[2] == -20, "the press keeps X and Z");
    check(now[1] == 40.f * y + (1 - y) * 30.f, "the query center scales and rises by the lost radius");
    check(next[1] == 40.f + (1 - y) * 30.f, "the sweep start rises by the lost radius without scaling");
    check(std::abs((now[1] - 30) - y * (40 - 30)) < 1e-5f, "the queried sphere's bottom drops to Y times its height");
    const float over = 1.6128020f;
    check(course::pressedCenter(sphere, over)[1] == 40 * over && course::sweptCenter(sphere, over)[1] == 40 * over,
          "above 1 both only scale the center");

    const Bytes bsp = vehicleBsp();
    const course::KartGeometry geometry{bsp};
    const auto sweeps = course::sweptProbes(geometry, turned, y);
    const auto plain = course::sweptProbes(geometry, turned, 1);
    for (unsigned i = 0; i < geometry.bodyCount; ++i) {
        const auto& s = geometry.body[i];
        check(same(sweeps[i], course::localToWorld(turned, course::sweptCenter(s, y))), "sweep starts use the pose");
        check(same(plain[i], course::localToWorld(turned, s.center)), "unpressed sweep starts are the centers");
    }
}

void suspensionPlace() {
    const course::WheelGeometry axle{{60, 20, 80}, 1000, 100, 40, 15, 12};
    course::WheelState wheel;
    wheel.reset(axle, turned);
    wheel.initial = false;
    wheel.length = 30;
    wheel.tireRadius = 14;
    const Position3 down{-turned[1], -turned[5], -turned[9]};

    // Unpressed, the cast is what it always was.
    const auto plain = course::Suspension::place(axle, wheel, turned);
    const auto anchor = course::localToWorld(turned, axle.anchor * 1.f);
    const auto candidate = anchor + down * std::clamp(wheel.length + 5.f, 0.f, axle.travel);
    check(same(plain.anchor, anchor) && same(plain.candidate, candidate) &&
              same(plain.probe, candidate + down * ((wheel.tireRadius - axle.contactRadius) * 1.f)) &&
              plain.radius == axle.contactRadius,
          "an unpressed cast is unchanged");

    // Held at 0.3 with the vehicle's shrunk scale 0.5: the mount drops, the travel stops at 20, the
    // tire reaches with 0.3 of its radius and queries with its full contact radius.
    const course::WheelPress held{.3f, .5f};
    const auto pressed = course::Suspension::place(axle, wheel, turned, 1, {}, held);
    const auto low = course::localToWorld(turned, {60, 20 * .3f, 80});
    check(same(pressed.anchor, low), "the mount's height scales by Y");
    check(same(pressed.candidate, low + down * 20.f), "the travel stops at travel times the travel scale");
    check(same(pressed.probe, pressed.candidate + down * (14 * .3f - 12)), "the tire reaches with Y of its radius");
    check(pressed.radius == 12, "the query keeps the contact radius");
    wheel.length = 10;
    check(same(course::Suspension::place(axle, wheel, turned, 1, {}, held).candidate, low + down * 12.5f),
          "the travel extends by 5 times the travel scale");
    const Position3 lateral{3, 0, -1};
    check(same(course::Suspension::place(axle, wheel, turned, 1, lateral, held).probe,
               course::Suspension::place(axle, wheel, turned, 1, {}, held).probe + lateral),
          "a bike's lateral tire offset adds unchanged");

    // The rebound's overshoot lengthens the travel.
    const float over = 1.6128020f;
    wheel.length = 60;
    const auto stretched = course::Suspension::place(axle, wheel, turned, 1, {}, {over, over});
    check(std::abs(dot(down, stretched.candidate - stretched.anchor) - 40 * over) < 1e-3f,
          "an overshoot extends the travel limit");
}

// The spring's compression and length clamp follow the pressed travel limit.
void springLimit() {
    const Bytes kcl = floorKcl(0);
    const course::CoursePhysics physics(kcl);
    const course::CourseQuery query(physics, 0);
    const course::WheelGeometry axle{{0, 20, 0}, 1000, 100, 40, 15, 15};
    const course::Transform3 pose{1, 0, 0, 1000, 0, 1, 0, 10, 0, 0, 1, 1000};
    const course::WheelPress held{.3f, .5f};
    course::WheelState wheel;
    wheel.reset(axle, pose);
    wheel.initial = false;
    wheel.length = 18;
    const auto before = wheel.offset;
    const auto cast = course::Suspension::cast(query, axle, wheel, pose, 1, {}, held);
    check(bool(cast.contact.types & course::CoursePhysics::floorMask), "the pressed tire touches the floor");
    const auto force = cast.resolve(axle, wheel, 0, 1e9f, {}, 1, held);
    const float limit = 40 * .5f;
    check(wheel.length <= limit, "the spring clamps the length to the pressed limit");
    const auto delta = wheel.center - cast.anchor;
    const float compression = limit - std::max(0.f, dot(cast.down, delta));
    const float rate = dot(cast.down, before - delta);
    const auto expected = cast.down * -(axle.stiffness * compression + axle.damping * rate);
    check(gap(force.rotational, expected) < 1e-3f, "the spring compresses against the pressed limit");
}

struct Kart {
    Bytes kcl = floorKcl(0), bsp = vehicleBsp(), karts = parameterTable(true), drivers = parameterTable(false);
    course::CoursePhysics physics{kcl};
    course::KartGeometry geometry{bsp};
    course::DriverStats stats{karts, drivers, 0, 0, {}};
    Driver driver;

    explicit Kart(Position3 grid = {1000, 60, 1000}) : driver{physics, geometry, stats, grid, {0, 0, 0}, 0} {}
    void step() { driver.advance({.racing = true}); }
    // One update under a held crush press with this action step; returns the vertical velocity.
    float act(const race::ActionStep& action) {
        race::ItemDrive items;
        items.action = action;
        items.pressY = .3f;
        items.travelScale = .5f;
        driver.setItems(items);
        step();
        return driver.state().velocity[1];
    }
    float y() const { return driver.state().position[1]; }
};

bool same(const Driver& a, const Driver& b) {
    return a.pose() == b.pose() && a.bodySweeps() == b.bodySweeps() && a.state().velocity == b.state().velocity;
}

// A crush's drive for update t of the press: Y falls by 0.2 to 0.3, holds and releases at once to
// 1 without a recovery curve, and the travel scales by the larger of Y and a shrunk scale of 0.5.
race::ItemDrive drive(unsigned t) {
    constexpr std::array<float, 4> falling{.8f, .6f, .4f, .3f};
    race::ItemDrive result;
    result.pressY = t < falling.size() ? falling[t] : t < 60 ? .3f : 1;
    result.travelScale = std::max(result.pressY, .5f);
    return result;
}

// A pressed kart against an unpressed twin: apart from the first pressed update, lower while held
// and back after the release. Every pressed update leaves sweep starts from its final pose and
// press, which are neither the query centers nor the unscaled ones.
void pressedDriver() {
    Kart pressed, plain;
    for (unsigned t = 0; t < 400; ++t) pressed.step(), plain.step();
    check(same(pressed.driver, plain.driver), "twins settle alike");

    float sink = 0;
    bool sweeps = true, distinct = true, unscaled = false;
    for (unsigned t = 0; t < 400; ++t) {
        const auto items = drive(t);
        pressed.driver.setItems(items);
        pressed.step(), plain.step();
        if (t == 0) check(!same(pressed.driver, plain.driver), "the first pressed update already moves");
        if (items.pressY != 1) {
            const auto& pose = pressed.driver.pose();
            const auto expected = course::sweptProbes(pressed.geometry, pose, items.pressY);
            const auto& actual = pressed.driver.bodySweeps();
            for (unsigned i = 0; i < pressed.geometry.bodyCount; ++i) {
                const auto& sphere = pressed.geometry.body[i];
                sweeps = sweeps && same(actual[i], expected[i]);
                const auto query = course::localToWorld(pose, course::pressedCenter(sphere, items.pressY));
                distinct = distinct && gap(actual[i], query) > 1;
                unscaled = unscaled || gap(actual[i], course::localToWorld(pose, sphere.center)) < 1e-3f;
            }
        }
        if (t == 59) sink = plain.y() - pressed.y();
    }
    check(sweeps, "pressed sweep starts come from the final pose and press");
    check(distinct, "the sweep starts are not the pressed query centers");
    check(!unscaled, "pressed sweep starts are never the unscaled centers");
    check(sink > 5, "the held kart sinks, " + std::to_string(sink));
    check(std::abs(pressed.y() - plain.y()) < 1e-3f, "the released kart returns to its height");
}

// A pressed body sphere pushed out of the floor: the sweep starts collide() leaves are the pressed
// centers at the pushed position, not the unscaled ones.
void bodyContact() {
    const Bytes kcl = floorKcl(0), bsp = vehicleBsp();
    const course::CoursePhysics physics(kcl);
    const course::CourseQuery query(physics, 0);
    const course::KartGeometry geometry{bsp};
    course::RigidBody body(geometry);
    body.position = {1000, 5, 1000};
    auto previous = body.centers(geometry, .3f);
    for (auto& p : previous) p[1] += 10;
    const auto contact = body.collide(query, geometry, previous, .3f);
    check(contact.floor && body.position[1] > 5, "the pressed body is pushed out of the floor");
    check(previous == body.centers(geometry, .3f), "after a push the sweeps are the pressed centers");
    check(gap(previous[1], body.centers(geometry)[1]) > 1, "not the unscaled centers");
}

// A press the driver still holds is gone after a reset or a relocation: the next updates match a
// twin that never held one.
void stalePress() {
    race::ItemDrive held;
    held.pressY = .3f;
    held.travelScale = .5f;
    {
        Kart pressed, plain;
        for (unsigned t = 0; t < 30; ++t) pressed.step(), plain.step();
        pressed.driver.setItems(held);
        pressed.driver.reset({1000, 60, 1000}, {0, 0, 0});
        plain.driver.reset({1000, 60, 1000}, {0, 0, 0});
        check(same(pressed.driver, plain.driver), "a reset reseeds the sweeps from the new pose");
        bool alike = true;
        for (unsigned t = 0; t < 40; ++t)
            pressed.step(), plain.step(), alike = alike && same(pressed.driver, plain.driver);
        check(alike, "a reset drops the held press");
    }
    {
        Kart pressed, plain;
        for (unsigned t = 0; t < 30; ++t) pressed.step(), plain.step();
        pressed.driver.setItems(held);
        pressed.driver.relocate({1500, 200, 1500}, 90);
        plain.driver.relocate({1500, 200, 1500}, 90);
        bool alike = same(pressed.driver, plain.driver);
        for (unsigned t = 0; t < 200; ++t)
            pressed.step(), plain.step(), alike = alike && same(pressed.driver, plain.driver);
        check(alike, "a relocation drops the held press");
    }
}

// A locked action update with a hop's push, and with the crush update's clamp (0x80569A1C).
race::ActionStep actionStep(float hop, bool crush) {
    race::ActionStep step;
    step.locked = true;
    step.push = {0, hop, 0};
    step.noRise = crush;
    return step;
}

// High above the floor only gravity and the action move a kart vertically. A crush update drops a
// rising external velocity to zero before the kart moves and leaves a falling one alone. Neither
// a replacing action's push nor the updates after the crush ends are clamped, although the press
// still holds.
void crushClamp() {
    const Position3 high{1000, 3000, 1000};
    const auto hop = actionStep(30, false), held = actionStep(0, false), crush = actionStep(0, true);
    Kart crushed(high), twin(high), still(high);
    crushed.act(hop), twin.act(hop);
    const float stopped = crushed.act(crush), rising = twin.act(held), dropped = still.act(held);
    check(!crushed.driver.grounded() && rising > 20, "the hop rises, " + std::to_string(rising));
    check(stopped < 0 && stopped == dropped, "a crush update starts the fall from rest, " + std::to_string(stopped));
    bool falling = true;
    for (unsigned t = 0; t < 15; ++t) {
        const float before = crushed.y();
        crushed.act(crush), twin.act(held);
        falling = falling && crushed.y() < before && crushed.driver.state().velocity[1] < 0;
    }
    check(falling && twin.driver.state().velocity[1] > 0, "the crush keeps the kart from rising on every update");

    Kart a(high), b(high);
    for (unsigned t = 0; t < 10; ++t) a.act(held), b.act(held);
    bool alike = true;
    for (unsigned t = 0; t < 10; ++t) a.act(crush), b.act(held), alike = alike && same(a.driver, b.driver);
    check(alike, "a falling kart's crush changes nothing");

    // A side swipe replaces the crush: its push and the update after it rise.
    Kart replaced(high);
    replaced.act(hop);
    for (unsigned t = 0; t < 3; ++t) replaced.act(crush);
    const float swipe = replaced.act(actionStep(40, false)), next = replaced.act(held);
    check(swipe > 0 && next > 0 && next < swipe, "a replacing push rises through the held press");

    // The crush ends with the press held; a new hop then rises on its update and the next.
    Kart ended(high);
    ended.act(hop);
    for (unsigned t = 0; t < 3; ++t) ended.act(crush);
    for (unsigned t = 0; t < 5; ++t) ended.act({});
    const float again = ended.act(hop), after = ended.act({});
    check(again > 0 && after > 0, "after the crush ends a rise is kept through the held press");
}

}  // namespace

int main() {
    bodyCenters();
    suspensionPlace();
    springLimit();
    pressedDriver();
    bodyContact();
    stalePress();
    crushClamp();
    std::cout << (failures ? std::to_string(failures) + " FAILED\n" : "PASS\n");
    return failures ? 1 : 0;
}
