#include "kart.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

using namespace port::kart;

static void check(bool condition, const char* name) {
    if (condition) return;
    std::fprintf(stderr, "kart failed: %s\n", name);
    std::exit(1);
}

static void hopTest() {
    Hop hop{8, 0, -1};
    const auto launch = hop.advance(0.5f);
    check(!launch.landed && launch.dampedVelocity == 4 && hop.height == 3, "hop takeoff");
    hop.advance(0.5f);
    check(hop.velocity == 0.5f && hop.height == 3.5f, "hop ascent");
    hop.advance(0.5f);
    check(hop.velocity == -0.75f && hop.height == 2.75f, "hop descent");
    hop.advance(0.5f);
    const auto landing = hop.advance(0.5f);
    check(landing.landed && landing.height < 0 && hop.height == 0 && hop.velocity == 0, "land");
    Hop exact{-1, 1, 0};
    check(!exact.advance(1).landed && exact.velocity == -1, "exact floor");
    check(exact.advance(1).landed && exact.velocity == 0, "below floor");
    Hop split{1.00000011920928955078125f, 1, -1.0000002384185791015625f};
    check(split.advance(1.00000011920928955078125f).velocity == 0, "round product before adding");
    Hop invalid{std::numeric_limits<float>::quiet_NaN(), 0, -1};
    check(!invalid.advance(1).landed && std::isnan(invalid.height), "unordered height");

    for (unsigned mask = 0; mask < 8; ++mask) {
        Rider rider{(mask & 1 ? 0x80u : 0u) | (mask & 2 ? 0x40000u : 0u)};
        check(rider.canHop(mask >> 2) == (mask == 3), "hop permission");
    }
    check(HopSteering::evaluate(80, 0.25f, 19).applied(-1) == 0, "slow hop steering");
    check(HopSteering::evaluate(80, 0.25f, 20).applied(-1) == -1, "hop steering at threshold");
}

static void wheelieTest() {
    Rider rider{Rider::wheelie | 0x40080u};
    Wheelie wheelie{1, 0.25f, 20};
    check(rider.speedBonus(5) == 5, "wheelie bonus");
    check(!Wheelie::fastEnough(0.25f, 0.5f, 20), "slow wheelie");
    check(!Wheelie::fastEnough(0.75f, 0.5f, -1), "reversing wheelie");
    check(Wheelie::fastEnough(0.5f, 0.5f, 0), "wheelie threshold");
    wheelie.cancel(rider);
    check(rider.speedBonus(5) == 0 && rider.flags == 0x40080, "clear wheelie flag only");
    check(!wheelie.active && wheelie.frames == 0 && wheelie.pitch == 0, "reset wheelie");
}

static void boostTest() {
    Boosts boosts;
    boosts.profiles[0] = {0.25f, 1.1f, 0.3f, -1};
    boosts.profiles[5] = {0.50f, 1.2f, 0.7f, 100};
    check(!boosts.activate(boostCount, 1), "invalid slot");
    check(boosts.activate(0, 3) && boosts.activate(5, 2), "two boosts");
    check(!boosts.activate(0, 2) && !boosts.activate(0, 3), "cannot shorten existing boost");
    check(boosts.initialValue == 0.7f, "keep value after refused activation");

    auto first = boosts.advance();
    check(first.remaining && !first.expired && boosts.effect.speedFactor == 1.5f, "priority");
    check(boosts.timers[5] == 1 && boosts.timers[0] == 2, "tick both timers");
    auto second = boosts.advance();
    check(second.remaining && second.expired && !second.ended() && boosts.active == 1, "one expires");
    check(boosts.effect.speedLimit == 100 && boosts.effect.acceleration == 1.2f, "final priority frame");
    auto third = boosts.advance();
    check(third.ended() && !boosts.active && boosts.effect.speedFactor == 1.25f, "final active frame");
    auto idle = boosts.advance();
    check(!idle.ended() && !boosts.effect.boosting(), "no duplicate end");
    check(boosts.activate(0, 1) && boosts.activate(0, 2), "extend existing boost");
    boosts.reset();
    check(boosts.timers[0] == 0 && boosts.active == 1 && boosts.initialValue == 0.3f, "reset");
    check(boosts.advance().ended() && !boosts.active, "expire reset slot");
    boosts.activate(0, -32768);
    check(boosts.advance().remaining && boosts.timers[0] == 32767, "signed timer wrap");
    check(BoostEffect{1, 1, 5}.boosting(), "positive limit");
    check(!BoostEffect{1, 1, 0}.boosting(), "neutral effect");
}

int main() {
    hopTest();
    wheelieTest();
    boostTest();
    std::puts("kart hop, wheelie and boost tests passed");
}
