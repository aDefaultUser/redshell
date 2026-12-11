// Host input: button names, scripted presses and the controller bit layouts.
// The PAD/WPAD/KPAD handlers are exercised in test_hle_devices.cpp.
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <string>
#include <vector>

#include "redshell/input.h"

using namespace redshell;

TEST(Input, ParsesButtonsAndControllerModes) {
    EXPECT_EQ(parse_button("A"), button::kA);
    EXPECT_EQ(parse_button("start"), button::kStart);
    EXPECT_EQ(parse_button("+"), button::kStart);
    EXPECT_EQ(parse_button("Home"), button::kHome);
    EXPECT_EQ(parse_button("2"), button::kTwo);
    EXPECT_FALSE(parse_button("turbo"));
    EXPECT_EQ(parse_controller_mode("GC"), ControllerMode::GameCube);
    EXPECT_EQ(parse_controller_mode("wiimote"), ControllerMode::WiiRemote);
    EXPECT_EQ(parse_controller_mode("both"), ControllerMode::Both);
    EXPECT_FALSE(parse_controller_mode("keyboard"));
}

TEST(Input, ParsesScriptedPresses) {
    std::string error;
    const auto range = parse_press("150-155:A+start", &error);
    ASSERT_TRUE(range) << error;
    EXPECT_EQ(range->first, 150u);
    EXPECT_EQ(range->last, 155u);
    EXPECT_EQ(range->buttons, button::kA | button::kStart);

    const auto single = parse_press("42:b", &error);
    ASSERT_TRUE(single) << error;
    EXPECT_EQ(single->first, 42u);
    EXPECT_EQ(single->last, 42u);

    // A trailing '+' is the plus button, not a dangling separator.
    const auto plus = parse_press("10:a+", &error);
    ASSERT_TRUE(plus) << error;
    EXPECT_EQ(plus->buttons, button::kA | button::kStart);
    const auto plus_twice = parse_press("10:a++", &error);
    ASSERT_TRUE(plus_twice) << error;
    EXPECT_EQ(plus_twice->buttons, button::kA | button::kStart);
    const auto plus_alone = parse_press("10:+", &error);
    ASSERT_TRUE(plus_alone) << error;
    EXPECT_EQ(plus_alone->buttons, button::kStart);

    for (const char* bad : {"150-155", "155-150:A", "x-2:A", "1-2:turbo", "1-2:", ":A"}) {
        error.clear();
        EXPECT_FALSE(parse_press(bad, &error)) << bad;
        EXPECT_FALSE(error.empty()) << bad;
    }

    const std::vector<ScriptedPress> script = {*range, *single, {150, 150, button::kB}};
    EXPECT_EQ(scripted_buttons(script, 42), button::kB);
    EXPECT_EQ(scripted_buttons(script, 150), button::kA | button::kStart | button::kB);
    EXPECT_EQ(scripted_buttons(script, 155), button::kA | button::kStart);
    EXPECT_EQ(scripted_buttons(script, 156), 0u);
}

TEST(Input, MapsButtonsOntoControllerLayouts) {
    InputState state;
    state.buttons = button::kA | button::kStart | button::kUp | button::kL;
    EXPECT_EQ(gamecube_buttons(state), 0x0100 | 0x1000 | 0x0008 | 0x0040);
    // Upright the d-pad is unchanged; sideways, screen-up is the remote's right.
    EXPECT_EQ(wiimote_buttons(state, false), 0x0800 | 0x0010 | 0x0008);
    EXPECT_EQ(wiimote_buttons(state, true), 0x0800 | 0x0010 | 0x0002);
    state.buttons = button::kLeft | button::kOne | button::kTwo | button::kHome | button::kMinus | button::kB;
    EXPECT_EQ(wiimote_buttons(state, true), 0x0008 | 0x0200 | 0x0100 | 0x8000 | 0x1000 | 0x0400);
    EXPECT_EQ(gamecube_buttons(state), 0x0001 | 0x0200);  // only left and B exist on a GameCube pad
}

TEST(Input, ScriptedDirectionsPushTheStickLikeTheKeyboard) {
    const std::vector<ScriptedPress> script = {
        {10, 20, button::kRight | button::kTwo}, {15, 30, button::kLeft}, {40, 40, button::kUp}};
    InputState state = scripted_state(script, 10);
    EXPECT_EQ(state.buttons, button::kRight | button::kTwo);
    EXPECT_EQ(state.stick_x, 1.0f);
    EXPECT_EQ(state.stick_y, 0.0f);
    state = scripted_state(script, 15);  // left and right cancel, as on the keyboard
    EXPECT_EQ(state.stick_x, 0.0f);
    state = scripted_state(script, 25);
    EXPECT_EQ(state.stick_x, -1.0f);
    state = scripted_state(script, 40);
    EXPECT_EQ(state.stick_x, 0.0f);
    EXPECT_EQ(state.stick_y, 1.0f);
}

namespace {

constexpr float kPi = std::numbers::pi_v<float>;

// Mario Kart Wii's Wii Wheel reading (fn_80746C64, fn_8071D43C): the steering ratio is the
// angle of normalize(-g.z, (g.x - g.y) / sqrt 2) from (0, 1) over a 50 degree full lock, and
// the stick's x byte is 7 + trunc(7 * 1.08 * ratio), clamped to 0..14. The pitch is
// atan2(g.y, g.x) measured from -20 degrees; within 30 degrees the stick's y byte stays 7.
float mkw_steer(const Accel& g) {
    return std::atan2(-g.z, (g.x - g.y) / std::numbers::sqrt2_v<float>) / (50.0f * kPi / 180.0f);
}

int mkw_stick_x(const Accel& g) { return 7 + std::clamp(static_cast<int>(7.0f * 1.08f * mkw_steer(g)), -7, 7); }

float mkw_pitch(const Accel& g) { return std::atan2(g.y, g.x) * 180.0f / kPi + 20.0f; }

}  // namespace

TEST(Input, WiiWheelTiltsGravityAsMarioKartWiiSteers) {
    for (float steer = -1.0f; steer <= 1.0f; steer += 0.05f) {
        const Accel g = wii_wheel_accel(steer);
        EXPECT_NEAR(std::hypot(g.x, g.y, g.z), 1.0f, 1e-6f) << steer;  // gravity alone: no shake
        EXPECT_NEAR(mkw_pitch(g), 0.0f, 1e-3f) << steer;               // steering never pitches the wheel
        EXPECT_NEAR(mkw_steer(g), steer, 1e-5f) << steer;              // in proportion to the stick
    }

    const Accel center = wii_wheel_accel(0.0f);
    EXPECT_FLOAT_EQ(center.x, std::cos(20.0f * kPi / 180.0f));
    EXPECT_FLOAT_EQ(center.y, -std::sin(20.0f * kPi / 180.0f));
    EXPECT_EQ(center.z, 0.0f);
    EXPECT_EQ(mkw_steer(center), 0.0f);  // no drift
    EXPECT_EQ(mkw_stick_x(center), 7);
    EXPECT_EQ(mkw_stick_x(wii_wheel_accel(-1.0f)), 0);  // full left
    EXPECT_EQ(mkw_stick_x(wii_wheel_accel(1.0f)), 14);  // full right
    EXPECT_EQ(mkw_stick_x(wii_wheel_accel(-0.5f)), 4);
    EXPECT_EQ(mkw_stick_x(wii_wheel_accel(0.5f)), 10);
    EXPECT_EQ(mkw_stick_x(wii_wheel_accel(2.0f)), 14);  // out of range input is clamped

    const Accel from_nan = wii_wheel_accel(std::numeric_limits<float>::quiet_NaN());  // centered
    EXPECT_EQ(from_nan.x, center.x);
    EXPECT_EQ(from_nan.y, center.y);
    EXPECT_EQ(from_nan.z, center.z);
}
