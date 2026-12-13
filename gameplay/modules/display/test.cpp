#include "display.hpp"

#include <cstdio>
#include <cstdlib>
#include <limits>

using namespace port::display;

namespace {
unsigned checks = 0;
void check(bool condition, int line) {
    ++checks;
    if (!condition) {
        std::fprintf(stderr, "display test failed at line %d\n", line);
        std::exit(1);
    }
}
#define CHECK(...) check((__VA_ARGS__), __LINE__)

void testFade() {
    Fader fader{};
    CHECK(!fader.begin(Fade::out));
    CHECK(!fader.set(Fade::in));
    CHECK(!fader.advance()->notify(3));
    fader.duration = 3;
    CHECK(fader.begin(Fade::in));
    CHECK(!fader.begin(Fade::in));
    for (auto alpha : {255, 170, 85, 0}) {
        CHECK(!fader.advance()->notify(3));
        CHECK(fader.state == Fade::in && fader.alpha == alpha);
    }
    auto complete = fader.advance();
    CHECK(complete->notify(1) && !complete->notify(2));
    CHECK(fader.state == Fade::clear && fader.alpha == 0);
    CHECK(fader.begin(Fade::out) && fader.frame == 0);
    for (auto alpha : {0, 85, 170, 255, 255}) {
        CHECK(!fader.advance()->notify(3));
        CHECK(fader.state == Fade::out && fader.alpha == alpha);
    }
    complete = fader.advance();
    CHECK(complete->notify(2) && !complete->notify(1));
    CHECK(fader.state == Fade::opaque && fader.alpha == 255);
    CHECK(!fader.advance()->notify(3));

    fader.duration = 0;
    CHECK(fader.begin(Fade::in));
    CHECK(!fader.advance()->notify(1));
    CHECK(fader.advance()->notify(1) && fader.alpha == 255);
    CHECK(fader.advance()->elapsed == 0 && fader.alpha == 0);
    fader.state = Fade::out;
    fader.duration = fader.frame = 65535;
    CHECK(!fader.advance()->notify(2) && fader.frame == 0 && fader.alpha == 255);
    fader.state = static_cast<Fade>(42);
    CHECK(!fader.advance() && fader.frame == 0 && fader.alpha == 255);

    for (unsigned duration = 1; duration <= 256; ++duration) {
        fader.duration = duration;
        CHECK(fader.set(Fade::opaque) && fader.begin(Fade::in));
        for (unsigned frame = 0; frame <= duration; ++frame) {
            const auto alpha = fader.alpha;
            CHECK(fader.advance()->elapsed == frame);
            CHECK(fader.alpha <= alpha && fader.alpha == 255 - 255 * frame / duration);
        }
        CHECK(fader.advance()->notify(1));
    }
}

void testOrientation() {
    Camera camera;
    camera.flags = 0xf8;
    camera.move({1, 2, 3});
    CHECK(camera.position == Vector{1, 2, 3} && camera.flags == 0xf0);
    Posture pose{Facing::lookAt, {0, 1, 0}, {3, 4, 5}, {1, 1, 1}, 45};
    CHECK(camera.orient(pose));
    CHECK(camera.flags == 0xf1 && camera.facing.up == pose.up && camera.facing.target == pose.target);
    CHECK(camera.facing.angles == Vector{} && camera.facing.twist == 0);
    camera.flags |= CameraFlags::validView;
    pose.twist = 180;
    CHECK(!camera.orient(pose) && camera.flags == 0xf9);
    pose.mode = Facing::aim;
    CHECK(camera.orient(pose) && camera.flags == 0xf4 && camera.facing.twist == 180);
    CHECK(!camera.orient(pose));
    pose.twist = -0.f;
    CHECK(camera.orient(pose));
    pose.twist = 0.f;
    CHECK(!camera.orient(pose));
    pose.mode = Facing::rotation;
    CHECK(camera.orient(pose) && camera.flags == 0xf2 && camera.facing.angles == pose.angles);
    pose.target = {};
    CHECK(!camera.orient(pose));
    pose.angles[1] = std::numeric_limits<float>::quiet_NaN();
    CHECK(camera.orient(pose) && camera.orient(pose));
    pose.mode = static_cast<Facing>(0xffffffffu);
    CHECK(!camera.orient(pose) && camera.flags == 0xf2);

    std::array<float, 4> overlapping{1, 2, 3, 4};
    const auto flags = moveCamera([&](unsigned i) { return overlapping[i]; },
                                  [&](unsigned i, float v) { overlapping[i + 1] = v; },
                                  [] { return 8u; });
    CHECK(flags == 0 && overlapping == std::array<float, 4>{1, 1, 1, 1});
}

void testProjection() {
    Camera camera;
    camera.flags = 0x42ff;
    camera.project(Perspective{60, 1.5, 1, 500});
    CHECK(camera.flags == 0x422f && camera.projection == Projection::perspective);
    CHECK(camera.perspective.values() == std::array<double, 4>{60, 1.5, 1, 500});
    camera.project(Orthographic{0, 720, 0, 1280, 0, 10});
    CHECK(camera.flags == 0x424f && camera.projection == Projection::orthographic);
    CHECK(camera.orthographic.bounds() == std::array<double, 4>{0, 720, 0, 1280});
    CHECK(camera.perspective.nearPlane == 0 && camera.perspective.farPlane == 10);
    camera.resize({-1.5, 3.25, 640.75, 360.5});
    CHECK(camera.scissor == std::array<uint32_t, 4>{0, 3, 640, 360});
    CHECK(camera.viewport.width == 640.75);
    CHECK(Viewport::pixel(0x1p31) == 0x80000000u);
    CHECK(Viewport::pixel(0x1p32) == 0xffffffffu);
    CHECK(Viewport::pixel(std::numeric_limits<double>::quiet_NaN()) == 0xffffffffu);
    for (unsigned mask = 0; mask < 64; ++mask) {
        unsigned read = 0, written = 0;
        Viewport::copy([&](auto i) { return mask & (1u << i); },
                       [&](auto i) { read |= 1u << i; return i; },
                       [&](auto i, auto value) { CHECK(i == value); written |= 1u << i; });
        CHECK(read == mask && written == mask);
    }
}
}  // namespace

int main() {
    testFade();
    testOrientation();
    testProjection();
    std::printf("display: %u standalone checks passed\n", checks);
}
