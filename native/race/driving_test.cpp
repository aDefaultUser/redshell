// Driving checks without course files: the one-racer starting grid against starts recomputed from
// 0x80514368 for Retro Rewind courses, the yaw gates against rates recorded from the original, the
// handling after a bottomed landing without a body floor, and the soft wall shove and its state.
#include <bit>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "contact_grip.hpp"
#include "course_camera.hpp"
#include "dynamics.hpp"
#include "physics_math.hpp"
#include "soft_wall.hpp"
#include "yaw_gate.hpp"

namespace {
int failures = 0;

void expect(const char* name, float actual, std::uint32_t expected) {
    if (std::bit_cast<std::uint32_t>(actual) == expected) return;
    std::printf("%s: %.9g (%08x), expected %.9g (%08x)\n", name, actual, std::bit_cast<std::uint32_t>(actual),
                std::bit_cast<float>(expected), expected);
    ++failures;
}

void check(const char* name, bool ok) {
    if (ok) return;
    std::printf("%s: failed\n", name);
    ++failures;
}

struct Start {
    std::uint32_t position[3], rotation[3];
    std::uint16_t player{0xffff};
};

void put16(std::vector<std::uint8_t>& out, unsigned v) {
    out.push_back(std::uint8_t(v >> 8));
    out.push_back(std::uint8_t(v));
}
void put32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    put16(out, v >> 16);
    put16(out, v & 0xffff);
}

// A version 2520 course.kmp with only KTPT and one STGI entry.
std::vector<std::uint8_t> courseMap(const std::vector<Start>& starts, bool flipped, bool compact) {
    std::vector<std::uint8_t> ktpt{'K', 'T', 'P', 'T'}, stgi{'S', 'T', 'G', 'I'};
    put16(ktpt, unsigned(starts.size()));
    put16(ktpt, 0);
    for (const auto& start : starts) {
        for (const auto v : start.position) put32(ktpt, v);
        for (const auto v : start.rotation) put32(ktpt, v);
        put16(ktpt, start.player);
        put16(ktpt, 0);
    }
    put16(stgi, 1);
    put16(stgi, 0);
    for (const unsigned byte : {3u, flipped ? 1u : 0u, compact ? 1u : 0u, 0u}) stgi.push_back(std::uint8_t(byte));
    put32(stgi, 0);
    constexpr unsigned base = 16 + 2 * 4;
    std::vector<std::uint8_t> kmp{'R', 'K', 'M', 'D'};
    put32(kmp, std::uint32_t(base + ktpt.size() + stgi.size()));
    put16(kmp, 2);
    put16(kmp, base);
    put32(kmp, 2520);
    put32(kmp, 0);
    put32(kmp, std::uint32_t(ktpt.size()));
    kmp.insert(kmp.end(), ktpt.begin(), ktpt.end());
    kmp.insert(kmp.end(), stgi.begin(), stgi.end());
    return kmp;
}

void expectStart(const char* name, const std::vector<Start>& starts, bool flipped, bool compact,
                 const std::uint32_t (&expected)[3]) {
    const auto kmp = courseMap(starts, flipped, compact);
    const auto slot = native::course::startingGrid(kmp, 0, 1);
    for (unsigned i = 0; i < 3; ++i) {
        expect(name, slot.position[i], expected[i]);
        expect(name, slot.rotation[i], starts.front().rotation[i]);
    }
}

void trialGrid() {
    // Pole on the left and right, normal and compact grids, and a turned entry. Each start moves
    // a few ulps off its entry, as the original's first BEGIN does before the floor drop.
    expectStart("left pole", {{{0xc697e000, 0x44ca8000, 0x46fc1200}, {0, 0x43340000, 0}}}, false, false,
                {0xc697e000, 0x44ca8000, 0x46fc1201});
    expectStart("right pole", {{{0x42bdf74c, 0x44805e7f, 0x430f8560}, {0, 0x43340000, 0}}}, true, false,
                {0x42bdf750, 0x44805e7f, 0x430f855e});
    expectStart("turned", {{{0x42a9f127, 0x4500659a, 0x4520374c}, {0, 0xc33250a4, 0}}}, false, false,
                {0x42a9f128, 0x4500659a, 0x4520374c});
    expectStart("compact", {{{0xc728a3c0, 0x47879b0a, 0xc77b98fb}, {0, 0x42500000, 0}}}, false, true,
                {0xc728a3c0, 0x47879b0a, 0xc77b98fc});
    expectStart("compact right", {{{0x45f4fa60, 0x46a02800, 0x457a6157}, {0, 0x43870000, 0}}}, true, true,
                {0x45f4fa5f, 0x46a02800, 0x457a6156});
    expectStart("pitched", {{{0x4223efeb, 0x46102c94, 0xc432b77f}, {0xc1100000, 0x43340000, 0}}}, true, true,
                {0x4223eff0, 0x46102c94, 0xc432b77f});
    // Numbered entries: a field of one still takes the first, a full grid the one numbered 0.
    const std::vector<Start> numbered{{{0xc586f2b6, 0x465ce2cd, 0x40dda14f}, {0, 0x42b40000, 0}, 1},
                                      {{0x44fa0000, 0x447a0000, 0x447a0000}, {0, 0, 0}, 0}};
    expectStart("numbered", numbered, false, false, {0xc586f2b6, 0x465ce2cd, 0x40dda180});
    const auto kmp = courseMap(numbered, false, false);
    const auto pole = native::course::startingGrid(kmp, 0, 12);
    expect("numbered pole", pole.position[0], 0x44fa0000);
    expect("numbered pole", pole.position[2], 0x447a0000);
}

using native::course::Orientation;
using native::course::Position3;
using native::course::YawGate;

float bits(std::uint32_t v) { return std::bit_cast<float>(v); }

// A vehicle record with only the dimensions and two axles that a RigidBody requires.
std::vector<std::uint8_t> vehicleBsp() {
    std::vector<std::uint8_t> bsp(0x184);
    for (const float v : {100.f, 60.f, 160.f}) put32(bsp, std::bit_cast<std::uint32_t>(v));
    bsp.resize(0x1a4);
    for (unsigned axle = 0; axle < 2; ++axle) {
        put16(bsp, 1);
        put16(bsp, 0);
        for (const float v : {1000.f, 100.f, 40.f, 60.f, 0.f, axle ? -80.f : 80.f, 0.f, 15.f, 15.f, 0.f})
            put32(bsp, std::bit_cast<std::uint32_t>(v));
    }
    bsp.resize(0x25c);
    return bsp;
}

// One recorded update: the yaw rate before the gates (recomputed from the same update's
// KartMove and status), the rate the original kept (dynamics +0xE8), the physical rotation
// (dynamics +0xF0), the drawn orientation (+0x100, identity where not recorded) and the drive
// direction (KartMove +0x5C).
struct YawCase {
    const char* name;
    std::uint32_t base, recorded;
    std::uint32_t rotation[4], direction[3];
    YawGate gate;
    std::uint32_t orientation[4]{0, 0, 0, 0x3f800000};
};

Orientation quaternion(const std::uint32_t (&v)[4]) { return {bits(v[0]), bits(v[1]), bits(v[2]), bits(v[3])}; }

void yawGates() {
    const YawCase cases[] = {
        // c0r0v0 4629: the fade starts at 30 updates and drops the left turn.
        {"left turn at 30", 0xb56215ac, 0, {0xbd1fab69, 0x3f1ed272, 0x3e57e924, 0x3f4120bf},
         {0x3f58fbbe, 0x3ef4733c, 0x3e6d2096}, {.airtime = 30}},
        // c0r2v0 3597: a right turn fades by .025 per update past 30.
        {"fade at 46", 0x3c653db1, 0x3c098b6b, {0xbdb6052b, 0xbf3021a4, 0x3daf1bc6, 0xbf37138e},
         {0x3f7fd0c0, 0, 0x3d1b87f8}, {.airtime = 46}},
        // c10r1v0 3207: none past 70.
        {"long flight", 0xb888130a, 0, {0xbe2b93b5, 0x3f3bd5dc, 0x3e579e75, 0x3f1fb688},
         {0x3f5d3d20, 0x3f003355, 0xbd462911}, {.airtime = 71}},
        // c0r0v0 4602: a boost ramp flight with the trick window open.
        {"ramp window", 0xa7bcb2ad, 0, {0xbe0f0c2d, 0x3f19462a, 0x3dee67d0, 0x3f47b09d},
         {0x3f58fbbe, 0x3ef4733c, 0x3e6d2096}, {.rampWindow = true, .airtime = 3}},
        // c0r1v1 5452: a body turned more than 60 degrees from the drive direction, in the air.
        {"angle in the air", 0xbb647438, 0xbb552365, {0xbdc02465, 0x3ecc5f76, 0x3f243d6d, 0x3f25f575},
         {0x3f7ab407, 0x3e40c8cd, 0xbd9801a6}, {.airtime = 12}},
        // c10r1v1 4050: the same on the ground.
        {"angle on the ground", 0x3ca5454e, 0x3c92e4b9, {0xbd7ba475, 0xbe1619a9, 0xbc94562d, 0x3f7cb413},
         {0xbf77692b, 0x3e613059, 0x3e07e9c6}, {.grounded = true}},
        // c19r3v1 4208: a steerable jump pad keeps its turn after 98 updates; the angle still counts.
        {"steerable pad", 0xb9ee9a7d, 0xb9ab90c5, {0xbeeb1b26, 0x3e6ac97d, 0xbdfd9733, 0xbf5968ff},
         {0xbefc695b, 0x3e7f5a00, 0x3f55625f}, {.steerablePad = true, .airtime = 98}},
        // c20r0v0 4615: the drawn orientation is 60.4 degrees off the drive direction, the
        // physical rotation 9.7, and the rate stays whole.
        {"drawn orientation apart", 0x3b9c29b5, 0x3b9c29b5, {0x3c738666, 0x3dc43226, 0x3e7ed932, 0xbf76b32e},
         {0xbe8a35ee, 0x3e5892e5, 0x3f7079ed}, {.airtime = 17}, {0xbd0b54a0, 0xbeb19487, 0x3e9b2787, 0xbf631081}},
    };
    native::course::RigidBody body{native::course::KartGeometry{vehicleBsp()}};
    for (const auto& c : cases) {
        body.rotation = quaternion(c.rotation);
        body.orientation = quaternion(c.orientation);
        const Position3 direction{bits(c.direction[0]), bits(c.direction[1]), bits(c.direction[2])};
        auto gate = c.gate;
        gate.degrees = native::course::gateDegrees(body, direction);
        expect(c.name, native::course::gateYaw(bits(c.base), gate), c.recorded);
    }
}

// The handling after an update whose body record took its floor from bottomed wheels, with the
// wheels' handling sum and count (KartMove +0xC4, +0xC8) from the original's contact pass.
void bottomedGrip() {
    using native::course::bottomedHandling;
    expect("one wheel, body clear", bottomedHandling(bits(0x3f333333), 1, false), 0x3f59999a);
    expect("three wheels, body clear", bottomedHandling(bits(0x40066666), 3, false), 0x3f466666);
    expect("two wheels, body touching", bottomedHandling(bits(0x3e117d6b), 2, true), 0x3d41fc8f);
    expect("one wheel, body query skipped", bottomedHandling(bits(0x3f333333), 1, true), 0x3eb33333);
    expect("no wheel", bottomedHandling(0, 0, false), 0x3f800000);
}

using native::course::SoftWall;
using native::course::SoftWallContacts;

// Recorded shoves: the soft wall normal (status +0x34), the kart's Y scale and KartMove's smoothed up
// of an update with status +0x10 bit 8, its position then, and the position before its body query.
void softShoves() {
    struct Shove {
        const char* name;
        bool steep;
        std::uint32_t scale, normal[3], up[3], mid[3], before[3];
    };
    const Shove cases[] = {
        // c13r0v1 321: a wall facing a little up shoves 5 along its part in the smoothed up plane.
        {"soft wall facing up", false, 0x3f800000, {0x3ee3b62b, 0, 0x3f6549ab}, {0xba0b99a0, 0x3f7fc124, 0x3d33567a},
         {0xc63af411, 0x45ddc852, 0xc629f2b7}, {0xc63aeb2a, 0x45ddc6c3, 0xc629e0d3}},
        // c10r0v0 3910: facing down adds 10 times how far.
        {"soft wall facing down", false, 0x3f800000, {0xbf800001, 0, 0}, {0x3d787a3f, 0x3f7f2877, 0xbd5c13da},
         {0xc68fef3a, 0x4545ba7f, 0xc59db998}, {0xc68ffa6b, 0x4545bfee, 0xc59db9bd}},
        // c14r3v0 1498: a steep wall shoves 10 along the normal itself.
        {"steep wall", true, 0x3f800000, {0x3f7fffff, 0, 0}, {0x3ce94388, 0x3f7f57b7, 0xbd8695cd},
         {0x468d98a7, 0x45ca1de9, 0x45bf15b9}, {0x468daca7, 0x45ca1de9, 0x45bf15b9}},
        // c47r3v0 7754: a press to .3 scales the steep strength before the normal.
        {"pressed steep wall", true, 0x3e99999a, {0x3f5fbdd2, 0, 0xbef8cda0}, {0x3dece6ee, 0x3f7b2c2e, 0xbe1e90a1},
         {0x45d17aff, 0x463811d2, 0x46b1630b}, {0x45d18ff9, 0x463811d2, 0x46b16021}},
    };
    for (const auto& c : cases) {
        const SoftWall soft{.contact = true, .pushing = true, .steep = c.steep, .timer = 5,
                            .normal = {bits(c.normal[0]), bits(c.normal[1]), bits(c.normal[2])}};
        const auto push = soft.push({bits(c.up[0]), bits(c.up[1]), bits(c.up[2])}, bits(c.scale));
        for (unsigned i = 0; i < 3; ++i) expect(c.name, bits(c.mid[i]) + push[i], c.before[i]);
    }
    // A press scales the plain shove's strength too, here exactly by half.
    const SoftWall facingDown{.contact = true, .pushing = true, .timer = 5, .normal = {bits(0xbf800001), 0, 0}};
    const Position3 up{bits(0x3d787a3f), bits(0x3f7f2877), bits(0xbd5c13da)};
    const auto full = facingDown.push(up, 1), pressed = facingDown.push(up, .5f);
    for (unsigned i = 0; i < 3; ++i)
        expect("pressed soft wall", pressed[i], std::bit_cast<std::uint32_t>(full[i] * .5f));
}

// The contact pass after an update's queries (0x80594BD4) and the steep wall's end (0x80596A74).
void softState() {
    using Wheel = SoftWallContacts::Wheel;
    const Wheel soft{.soft = true, .floor = true, .normal = {-1, 0, 0}, .bottom = 10};
    const Wheel floor{.floor = true, .bottom = 0};
    SoftWallContacts seen{.wheels = {soft, floor, floor, floor}, .wheelCount = 4};
    SoftWall kart;
    kart.update(seen);
    check("a kart's soft wheel marks the contact", kart.contact && !kart.pushing && !kart.timer);
    // EGG's normalise leaves (-1, 0, 0) an ulp long, as recorded in c10r0v0 3910.
    expect("wheel soft normal", kart.normal[0], 0xbf800001);

    seen.bodySoft = true;
    seen.bodyWallNormal = {0, 0, -1};
    SoftWall shoved;
    shoved.update(seen);
    check("a soft body wall shoves for 10 updates", shoved.pushing && shoved.timer == 10);
    expect("summed soft normal", shoved.normal[2], 0xbf3504f3);
    const SoftWallContacts nothing{.wheelCount = 4};
    for (unsigned i = 0; i < 9; ++i) shoved.update(nothing);
    check("the shove lasts", shoved.contact && shoved.pushing && shoved.timer == 1);
    shoved.update(nothing);
    check("the shove ends with the contact", !shoved.contact && !shoved.pushing && !shoved.timer);

    seen.bodySoft = false;
    seen.bike = true;
    SoftWall bike;
    bike.update(seen);
    check("a bike's soft wheel shoves", bike.pushing && bike.timer == 10);

    seen.wheels[0].bottom = 40;
    SoftWall high;
    high.update(seen);
    check("a soft wall 40 above the floor wheels", !high.contact && !high.pushing);

    // A body wall facing up without floor, crossed against the body's lift.
    SoftWallContacts steepWall{.wheels = {floor, floor, Wheel{}, Wheel{}},
                               .wheelCount = 4,
                               .bodyWall = true,
                               .bodyWallNormal = {-.3f, .95f, 0},
                               .bodyLift = {.5f, 3, 0}};
    SoftWall steep;
    steep.update(steepWall);
    check("a steep wall shoves for 20 updates", steep.contact && steep.pushing && steep.steep && steep.timer == 20);
    expect("steep normal", steep.normal[0], 0xbf800001);
    for (unsigned i = 0; i < 20; ++i) steep.update(steepWall);
    check("a steep wall renews only after its timer", steep.steep && steep.timer == 20);
    steepWall.bodyLift = {};
    for (unsigned i = 0; i < 20; ++i) steep.update(steepWall);
    check("the steep wall outlasts its shove against a wall", steep.steep && !steep.pushing && !steep.contact);
    steepWall.wheels[2] = steepWall.wheels[3] = floor;
    steep.update(steepWall);
    check("the steep wall ends with every wheel down", !steep.steep);

    // 0x805B6A9C: a wall hit without floor facing away from the steep normal is dropped.
    native::course::GroundContact wall;
    wall.types = 1u << 12;
    wall.wallNormal = {0, 0, 1};
    check("drops a wall turned away", native::course::dropsSteepWall(Position3{1, 0, 0}, wall));
    check("keeps it without a steep wall", !native::course::dropsSteepWall(std::nullopt, wall));
    check("keeps a wall facing along", !native::course::dropsSteepWall(Position3{0, 0, 1}, wall));
    wall.types |= 1;
    check("keeps a wall with a floor", !native::course::dropsSteepWall(Position3{1, 0, 0}, wall));
}
}  // namespace

int main() {
    trialGrid();
    yawGates();
    bottomedGrip();
    softShoves();
    softState();
    if (failures) return 1;
    std::puts("driving checks passed");
}
