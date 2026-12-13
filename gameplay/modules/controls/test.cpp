#include "controls.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <source_location>

namespace {
using namespace port::controls;
unsigned checks;

void check(bool ok, std::source_location where = std::source_location::current()) {
    ++checks;
    if (!ok) {
        std::fprintf(stderr, "controls check failed at line %u\n", where.line());
        std::exit(1);
    }
}

void repeat() {
    RepeatTimer clock;
    constexpr auto repeat = RepeatTimer::repeatFlag;
    check(clock.update(8, 8, 0, 0, 10, 3) == (8u | repeat));
    for (unsigned i = 1; i < 90000; ++i) {
        const bool due = i >= 10 && (i - 10) % 3 == 0;
        check(clock.update(8, 0, 0, 1, 10, 3) == (due ? 8u | repeat : 8u));
    }
    check(clock.update(0, 0, 8, 1, 8, 3) == 0);
    check(clock.elapsed == 0 && clock.deadline == 8);
    check(clock.update(4, 4, 0, 1, 8, 0) == 4);
    check(RepeatTimer::Tick{40003}.time() == 3);
    check(RepeatTimer::Tick{65537}.time() == 1);
}

void filter() {
    constexpr Acceleration filter{1, 0.5f};
    for (float delta : {-0.5f, 0.5f}) {
        auto filtered = filter.smooth(2, delta, Acceleration::magnitude(delta));
        check(filtered.weight == 0.03125f && filtered.sample == 2 + delta * 0.03125f);
        check(!filter.deadZone(2, delta).changed);
    }
    check(!filter.deadZone(2, -1).changed);
    check(!filter.deadZone(2, 1).changed);
    check(filter.deadZone(2, -2).sample == 1.5f);
    check(filter.deadZone(2, 2).sample == 2.5f);
    check(filter.smooth(2, -3, 3).sample == 0.5f);
    check(!filter.deadZone(0, std::numeric_limits<float>::quiet_NaN()).changed);
}

void sticks() {
    check(Stick{3, 4}.circle(5, 9).y == 0);
    check(Stick{3, 4}.circle(0, 10).x == 0.3f);
    check(Stick{3, 4}.circle(2, 5).y == 0.8f);
    check(cross(10, -10, 10, 100).squared() == 0);
    check(std::signbit(cross(-1, 0, 10, 100).x));
    check(cross(55, 0, 10, 100).x == 0.5f);
    for (int x = -128; x <= 127; ++x) {
        for (int y = -128; y <= 127; ++y) {
            const auto radial = Stick{float(x), float(y)}.circle(8, 95);
            const auto axial = cross(x, y, 8, 95);
            check(radial.squared() <= 1.000001f && axial.squared() <= 1.000001f);
            check(axial.x * x >= 0 && axial.y * y >= 0 && radial.x * x >= 0 && radial.y * y >= 0);
        }
    }
}

void reports() {
    constexpr Report older{0x0008aaa9, 0x808100ff};
    constexpr Pad legacy = older.decode(Format::spec0);
    check(legacy.buttons == 0x140 && legacy.axes == std::array<int8_t, 4>{1, 0, 127, -128});
    check(older.decode(Format::spec1).buttons == 0x40);
    check(Report{0x0080a9aa, 0}.decode(Format::spec1).buttons == 0x120);
    constexpr Report sample{0xc08800ff, 0x12345678};
    constexpr std::array<std::array<uint8_t, 6>, 5> expected{{
        {0x12, 0x34, 0x50, 0x60, 0x70, 0x80},
        {0x10, 0x20, 0x34, 0x56, 0x70, 0x80},
        {0x10, 0x20, 0x30, 0x40, 0x56, 0x78},
        {0x12, 0x34, 0x56, 0x78, 0, 0},
        {0x12, 0x34, 0, 0, 0x56, 0x78},
    }};
    for (unsigned mode = 0; mode < 8; ++mode) {
        auto status = sample.decode(Format::spec2, mode);
        const auto& e = expected[mode <= 4 ? mode : 0];
        check(status.buttons == 0x88 && !status.awaitingOrigin);
        check(status.axes[0] == -128 && status.axes[1] == 127);
        check(status.axes[2] == e[0] - 128 && status.axes[3] == e[1] - 128);
        check(status.triggers[0] == e[2] && status.triggers[1] == e[3]);
        check(status.pressure[0] == e[4] && status.pressure[1] == e[5]);
    }
    Pad origin;
    origin.axes = {127, -128, -1, 2};
    origin.triggers = {0x90, 0x68};
    const auto pad = sample.decode(Format::spec2, 3, 0x09001234, origin);
    check(!pad.awaitingOrigin && pad.axes == std::array<int8_t, 4>{-128, 127, -109, -78});
    check(pad.triggers[0] == 0 && pad.triggers[1] == 16);
    const auto wireless = Report{0x000000ff, 0x12345678}.decode(Format::spec2, 3, 0x09000123, origin);
    check(wireless.awaitingOrigin && wireless.axes == std::array<int8_t, 4>{});
    check(wireless.triggers[0] == 0x56 && wireless.triggers[1] == 0x78);
    for (int neutral = -128; neutral <= 127; ++neutral) {
        for (int raw = -128; raw <= 127; ++raw) {
            const auto adjusted = static_cast<int8_t>(saturateAxis(raw, neutral) - neutral);
            check(adjusted == std::clamp(raw - neutral, -128, 127));
        }
    }
}
} // namespace

int main() {
    repeat();
    filter();
    sticks();
    reports();
    std::printf("%u standalone controls checks passed\n", checks);
}
