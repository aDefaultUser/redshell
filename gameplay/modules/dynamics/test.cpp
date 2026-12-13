#include "dynamics.hpp"

#include <bit>
#include <cstdio>
#include <cstdlib>
#include <limits>

using namespace port::dynamics;

static void check(bool condition, const char* operation) {
    if (!condition) {
        std::fprintf(stderr, "dynamics: %s failed\n", operation);
        std::exit(1);
    }
}

int main() {
    constexpr std::array<std::int16_t, 5> timers{-32768, -1, 0, 1, 32767};
    for (auto first : timers)
        for (auto second : timers)
            check(RespawnTimers{first, second}.active() == (first > 0 || second > 0),
                  "positive respawn timer");

    Pose pose{};
    pose.rows = {{{1, 2, 3, -99}, {4, 5, 6, 42}, {7, 8, 9, 0}}};
    const std::array<Vec3, 3> axes{{{1, 4, 7}, {2, 5, 8}, {3, 6, 9}}};
    check(pose.axes() == axes, "translation omitted from basis");

    const Vec3 initial{8, -4, 0};
    const Vec3 target{-8, 12, 16};
    const auto blend = approach(initial, target, 0.25);
    check(blend.difference == Vec3{-16, 16, 16}, "surface difference");
    check(blend.step == Vec3{-4, 4, 4}, "scaled step");
    check(blend.velocity == Vec3{4, 0, 4}, "fractional blend");
    check(approach(initial, target, 0).velocity == initial, "zero blend");
    check(approach(initial, target, 1).velocity == target, "full blend");
    check(approach(initial, target, 2).velocity == Vec3{-24, 28, 32}, "unclamped blend");
    Vec3 velocity = initial;
    for (int frame = 0; frame < 4; ++frame)
        velocity = approach(velocity, target, 0.5).velocity;
    check(velocity == Vec3{-7, 11, 15}, "four consecutive updates");

    const Damping damping{0.5, 0.25};
    check(damping.road(velocity, true) == Vec3{-3.5f, 5.5f, 7.5f}, "primary road damping");
    check(damping.road(velocity, false) == Vec3{-1.75f, 2.75f, 3.75f}, "secondary road damping");
    check(damping.water(velocity, true) == Vec3{-3.5f, 0, 7.5f}, "vertical water reset");
    check(damping.water(velocity, false, 2.0f) == Vec3{-1.75f, 2, 3.75f}, "water baseline");

    const auto precise = approach({0, 0, 0}, {3, 3, 3}, 1.0 + 0x1.ap-25);
    check(precise.velocity.x == std::nextafter(3.0f, 4.0f), "factor retains double precision");
    const float nan = std::bit_cast<float>(0x7fc00123u);
    const auto decayed = damping.road({-0.0f, nan, std::numeric_limits<float>::infinity()}, true);
    check(std::signbit(decayed.x) && std::isnan(decayed.y) && std::isinf(decayed.z),
          "signed zero, NaN and infinity");
    std::puts("dynamics: standalone tests passed");
}
