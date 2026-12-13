// The landing steering correction against updates recorded from the original (KartMove dumps
// after the direction update: +0x38 smoothed up, +0x50 kept direction, +0x5C drive direction).
#include <bit>
#include <cstdint>
#include <cstdio>

#include "landing_turn.hpp"

using native::course::easeLandingTurn;
using native::course::Position3;

namespace {
Position3 vector(std::uint32_t x, std::uint32_t y, std::uint32_t z) {
    return {std::bit_cast<float>(x), std::bit_cast<float>(y), std::bit_cast<float>(z)};
}

int failures = 0;
void expect(const char* name, float actual, std::uint32_t expected) {
    if (std::bit_cast<std::uint32_t>(actual) == expected) return;
    std::printf("%s: %.9g, expected %.9g\n", name, actual, std::bit_cast<float>(expected));
    ++failures;
}
}  // namespace

int main() {
    // A landing turning right, eased by 2 on the same update and then on the next.
    const float right = easeLandingTurn(0, vector(0xbf4f994f, 0x3d19ce24, 0xbf157c9c),
                                        vector(0xbf3795ff, 0xb848b7c4, 0xbf326a75),
                                        vector(0x00000000, 0x3f800001, 0xb8900001));
    expect("right landing", right, 0xc0d6319c);
    expect("eased", easeLandingTurn(right, {}, std::nullopt, {}), 0xc096319c);
    expect("eased to zero", easeLandingTurn(-.693555832f, {}, std::nullopt, {}), 0);
    // A landing turning left on a slope.
    expect("left landing",
           easeLandingTurn(0, vector(0x3f212b65, 0xbcdbce1e, 0x3f46c77e), vector(0x3f2d92e3, 0xbd03a88e, 0x3f3bfd91),
                           vector(0x3cd8c69a, 0x3f7fdcd4, 0x3c9e3bb2)),
           0x3fd89ee2);
    // A cross product too short to square: its inverse root overflows and the angle is a right one.
    expect("denormal cross", easeLandingTurn(0, vector(0x1d0cbee3, 0, 0xbf800001), vector(0, 0, 0xbf800000),
                                             vector(0, 0x3f800001, 0)),
           0x42b00000);
    return failures != 0;
}
