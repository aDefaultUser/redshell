// The mini-turbo stages and Retro Rewind's handling gates (retro_handling.hpp). Expected values
// with a recording and input index come from the original's KartMove rows of that update.
#include <bit>
#include <cstdint>
#include <cstdio>
#include <initializer_list>

#include "retro_handling.hpp"

using namespace native::course;

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    if (ok) return;
    std::printf("FAIL %s\n", what);
    ++failures;
}
void bits(const char* what, float actual, std::uint32_t expected) {
    if (std::bit_cast<std::uint32_t>(actual) == expected) return;
    std::printf("FAIL %s: %.9g, expected %.9g\n", what, actual, std::bit_cast<float>(expected));
    ++failures;
}

// A drift's two charges, advanced a number of updates at one gain.
struct Charge {
    TurboRules rules;
    unsigned first{}, second{};
    unsigned stage() const { return turboStage(rules, first, second); }
    void run(unsigned gain, unsigned updates) {
        for (unsigned i = 0; i < updates; ++i) chargeTurbo(rules, first, second, gain);
    }
};

void floors() {
    constexpr float retro200 = 5.f / 3;
    // fastc2r1v0 input 1194, a 200cc Time Trial at engine factor 0.9: raw 115, effective 103.5.
    check(rawPanelFloor(retro200, true) == 115, "Time Trial panel floor stays 115");
    bits("Time Trial effective floor", effectiveFloor(rawPanelFloor(retro200, true), 1, .9f, 1, false), 0x42cf0000);
    // Outside Time Trials the class scales it, as the floor of every slot did before.
    check(effectiveFloor(rawPanelFloor(retro200, false), 1, .9f, 1, false) == (115 * retro200) * .9f,
          "a 200cc race scales the panel floor");
    check(rawPanelFloor(1, false) == 115 && rawPanelFloor(.8f, false) == 115, "a scale up to 1 keeps 115");
    // PAL: the scale is 1, and the effective floor is the former 115 times the engine factor.
    check(effectiveFloor(rawPanelFloor(1, false), 1, .8f, 1, false) == (115 * 1.f) * .8f, "PAL floor unchanged");
    // Surface and shrink, and the shrink bypass of ramps and half-pipes.
    check(effectiveFloor(115, .7f, 1, .5f, false) == 115 * (.7f * (1 * .5f)), "shrink and surface scale the floor");
    check(effectiveFloor(115, .7f, 1, .5f, true) == 115 * (1 * (1 * .5f)), "a ramp or half-pipe drops the shrink");
}

void palCharges() {
    Charge kart{{false, false, false, 0}};
    kart.run(5, 54);
    check(kart.first == 270 && kart.second == 0 && kart.stage() == 1, "PAL kart: 270 is still charging");
    kart.run(5, 1);
    check(kart.first == 275 && kart.second == 5 && kart.stage() == 2, "PAL kart: second charge on the same update");
    kart.run(5, 59);
    check(kart.second == 300 && kart.stage() == 2, "PAL kart: super above 300 only");
    kart.run(5, 1);
    check(kart.second == 305 && kart.stage() == 3, "PAL kart: super");
    kart.run(5, 50);
    check(kart.first == 275 && kart.second == 305, "PAL kart: charging stops at super");

    Charge bike{{false, true, false, 1}};
    bike.run(5, 100);
    check(bike.first == 275 && bike.second == 0 && bike.stage() == 2, "PAL bike: stops at the mini-turbo");
}

void retroCharges() {
    // Karts charge on through super to ultra, also a kart made to drift inside.
    for (const unsigned driftType : {0u, 2u}) {
        Charge kart{{true, false, true, driftType}};
        kart.run(5, 55);
        kart.run(5, 58);
        check(kart.second == 295 && kart.stage() == 2, "Retro kart: below 300");
        kart.run(5, 1);
        check(kart.second == 300 && kart.stage() == 3, "Retro kart: super from 300");
        kart.run(5, 49);
        check(kart.second == 545 && kart.stage() == 3, "Retro kart: super below 550");
        kart.run(5, 1);
        check(kart.second == 550 && kart.stage() == 4, "Retro kart: ultra from 550");
        kart.run(5, 10);
        check(kart.second == 550 && kart.first == 275, "Retro kart: charging stops at ultra");
    }
    // Without ultra mini-turbos the second charge goes on at super.
    Charge plain{{true, false, false, 0}};
    plain.run(5, 300);
    check(plain.stage() == 3 && plain.second > 550, "Retro kart without ultra: stays super");

    // An outside drift bike charges its only count on to super from 570, with ultra only.
    Charge outside{{true, true, true, 1}};
    outside.run(5, 113);
    check(outside.first == 565 && outside.stage() == 2, "Retro outside bike: below 570");
    outside.run(5, 1);
    check(outside.first == 570 && outside.stage() == 3, "Retro outside bike: super from 570");
    outside.run(5, 10);
    check(outside.first == 570 && outside.second == 0, "Retro outside bike: charging stops at super");
    Charge inside{{true, true, true, 2}};
    inside.run(5, 200);
    check(inside.first == 1000 && inside.stage() == 2, "Retro inside bike: no super");
    Charge noUltra{{true, true, false, 1}};
    noUltra.run(5, 200);
    check(noUltra.stage() == 2, "Retro outside bike without ultra: no super");
}

void releases() {
    bool mark = false;
    check(releaseDuration(2, 40, mark) == 40 && !mark, "mini-turbo");
    // c29r3v0 input 527: an outside drift bike's super, 40 three times.
    check(releaseDuration(3, 40, mark) == 120 && !mark, "super");
    // c76r3v0 input 727: a kart made to drift inside, 59 updates, released at ultra.
    check(releaseDuration(4, 59, mark) == 264 && mark, "ultra: (59 * 3 >> 1) * 3");
    // c47r2v0 input 707: a mini-turbo while the mark lasts, 35 * 3 >> 1.
    check(releaseDuration(2, 35, mark) == 52 && mark, "a shorter release while marked");
    check(releaseDuration(3, 35, mark) == 156, "a super release while marked");
    mark = false;
    check(releaseDuration(2, 35, mark) == 35, "the mark ends with the boosts");

    check(miniTurboFactor(false, 0) == 1.2f && miniTurboFactor(false, 2) == 1.2f, "slot 0 factor");
    bits("ultra factor", miniTurboFactor(true, 0), 0x3fa8f5c3);
    bits("ultra factor, outside drift", miniTurboFactor(true, 1), 0x3fa8f5c3);
    bits("ultra factor, inside drift", miniTurboFactor(true, 2), 0x3f9e353f);
    check(miniTurboFactor(true, 0) > 1.3f && miniTurboFactor(true, 2) < 1.3f, "the mushroom jump sees the outside one");
}

void brakeDrift() {
    check(brakeDriftAllowed(true, false, false) && brakeDriftAllowed(true, false, true), "200cc and 500cc");
    check(brakeDriftAllowed(false, true, false), "the setting outside Time Trials");
    check(!brakeDriftAllowed(false, true, true), "never in a 150cc Time Trial");
    check(!brakeDriftAllowed(false, false, false), "off without the setting");

    const BrakeDriftState all{true, true, true, true, true, true, false, false};
    check(brakeDrifting(all), "all held on the ground");
    auto without = [&](auto change) {
        auto s = all;
        change(s);
        return brakeDrifting(s);
    };
    // RKG 0x0B, accelerate, brake and drift without bit 0x10.
    check(!without([](auto& s) { s.dedicated = false; }), "0x0B without the dedicated bit");
    check(!without([](auto& s) { s.accelerate = false; }), "needs accelerate");
    check(!without([](auto& s) { s.brake = false; }), "needs brake");
    check(!without([](auto& s) { s.drift = false; }), "needs drift");
    check(!without([](auto& s) { s.manual = false; }), "needs manual controls");
    check(!without([](auto& s) { s.grounded = false; }), "needs the ground");
    check(!without([](auto& s) { s.boosting = true; }), "not while boosting");
    check(!without([](auto& s) { s.ramp = true; }), "not on a boost ramp");
}

void fastFall() {
    const auto none = fastFallGravity(0, false, 1, false);
    bits("grounded dynamics", none.dynamics, 0xbfa66666);
    bits("grounded wheels", none.wheels, 0xbfa66666);
    bits("first airborne update", fastFallGravity(1, false, 1, false).dynamics, 0xbfa66666);
    // fastc7r3v0 input 318 (stick 14) and fastc1r2v0 input 653 (stick 12), the second update.
    bits("full stick, dynamics", fastFallGravity(2, false, 1, false).dynamics, 0xc0051eb8);
    bits("full stick, wheels", fastFallGravity(2, false, 1, false).wheels, 0xc0051eb8);
    bits("stick 12, dynamics", fastFallGravity(2, false, 5 / 7.f, false).dynamics, 0xbfedb6db);
    bits("stick 12, wheels", fastFallGravity(2, false, 5 / 7.f, false).wheels, 0xbfedb6db);
    // fastc1r2v0 input 1296 (stick 8) after 33 updates.
    bits("stick 8", fastFallGravity(33, false, 1 / 7.f, false).dynamics, 0xbfb4a9b1);
    bits("stick down", fastFallGravity(30, false, -1, false).dynamics, 0xbfa66666);
    // A drift press on the last grounded update delays it to the 20th airborne update.
    bits("delayed at 19", fastFallGravity(19, true, 1, false).dynamics, 0xbfa66666);
    bits("delayed at 19, wheels", fastFallGravity(19, true, 1, false).wheels, 0xbfa66666);
    bits("delayed at 20", fastFallGravity(20, true, 1, false).dynamics, 0xc0051eb8);
    // A half-pipe flight resets the dynamics but not the wheels.
    bits("half-pipe dynamics", fastFallGravity(30, false, 1, true).dynamics, 0xbfa66666);
    bits("half-pipe wheels", fastFallGravity(30, false, 1, true).wheels, 0xc0051eb8);
}
}  // namespace

int main() {
    floors();
    palCharges();
    retroCharges();
    releases();
    brakeDrift();
    fastFall();
    if (failures) return 1;
    std::printf("retro handling checks passed\n");
    return 0;
}
