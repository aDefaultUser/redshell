// Host input: button names, scripted presses and the controller bit layouts.
// The PAD/WPAD/KPAD handlers are exercised in test_hle_devices.cpp.
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <optional>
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

TEST(Input, ParsesPlayersAndPerPlayerPresses) {
    EXPECT_EQ(parse_player("1"), 0u);
    EXPECT_EQ(parse_player("4"), 3u);
    for (const char* bad : {"0", "5", "", "one", "2x", "-1"}) EXPECT_FALSE(parse_player(bad)) << bad;

    std::string error;
    const auto second = parse_press("P2:100-110:a+b", &error);
    ASSERT_TRUE(second) << error;
    EXPECT_EQ(second->player, 1u);
    EXPECT_EQ(second->first, 100u);
    EXPECT_EQ(second->last, 110u);
    EXPECT_EQ(second->buttons, button::kA | button::kB);
    const auto fourth = parse_press("p4:7:+", &error);
    ASSERT_TRUE(fourth) << error;
    EXPECT_EQ(fourth->player, 3u);
    EXPECT_EQ(fourth->buttons, button::kStart);
    const auto unprefixed = parse_press("7:a", &error);
    ASSERT_TRUE(unprefixed) << error;
    EXPECT_EQ(unprefixed->player, 0u);  // player 1, as before players existed

    for (const char* bad : {"P5:1:a", "P0:1:a", "P:1:a", "p2", "P2:", "Px:1:a", "P2:1-2"}) {
        error.clear();
        EXPECT_FALSE(parse_press(bad, &error)) << bad;
        EXPECT_NE(error.find(bad), std::string::npos) << error;  // quotes the whole spec
    }
}

TEST(Input, ScriptsEachPlayerSeparately) {
    const std::vector<ScriptedPress> script = {
        {10, 20, button::kA, 0}, {15, 15, button::kRight, 1}, {15, 15, button::kB, 3}};
    EXPECT_EQ(scripted_buttons(script, 15), button::kA);  // player 1 by default
    EXPECT_EQ(scripted_buttons(script, 15, 1), button::kRight);
    EXPECT_EQ(scripted_buttons(script, 15, 2), 0u);
    EXPECT_EQ(scripted_buttons(script, 15, 3), button::kB);
    EXPECT_EQ(scripted_state(script, 15, 0).stick_x, 0.0f);
    EXPECT_EQ(scripted_state(script, 15, 1).stick_x, 1.0f);
}

TEST(Input, ScriptedPressesAddToLiveInput) {
    InputState live;
    live.buttons = button::kB;
    live.stick_x = -0.5f;
    live.stick_y = 0.25f;
    live.trigger_r = 0.75f;
    InputState scripted;
    scripted.buttons = button::kUp;
    scripted.stick_y = 1.0f;
    const InputState both = with_scripted(live, scripted);
    EXPECT_EQ(both.buttons, button::kB | button::kUp);
    EXPECT_EQ(both.stick_x, -0.5f);  // live steering kept
    EXPECT_EQ(both.stick_y, 1.0f);
    EXPECT_EQ(both.trigger_r, 0.75f);
    EXPECT_EQ(with_scripted(live, {}).stick_y, 0.25f);
}

TEST(Input, SinglePlayerGamepadSharesTheKeyboardsPlayer) {
    GamepadSlots slots(1, 0);
    EXPECT_EQ(slots.connect(7, "pad-a"), 0u);
    EXPECT_EQ(slots.connect(7, "pad-a"), 0u);  // reported twice: still one gamepad
    EXPECT_FALSE(slots.connect(8, "pad-b"));   // a spare
    EXPECT_FALSE(slots.player_of(8));
    EXPECT_EQ(slots.disconnect(7), 0u);
    EXPECT_FALSE(slots.disconnect(7));
    EXPECT_EQ(slots.connect(8, "pad-b"), 0u);  // the spare takes over
}

TEST(Input, GamepadsGoToPlayersWithoutTheKeyboardFirst) {
    GamepadSlots slots(3, 0);
    EXPECT_EQ(slots.connect(1, "a"), 1u);
    EXPECT_EQ(slots.connect(2, "b"), 2u);
    EXPECT_EQ(slots.connect(3, "c"), 0u);  // then shares the keyboard's player
    EXPECT_FALSE(slots.connect(4, "d"));

    GamepadSlots keyboard_on_two(2, 1);
    EXPECT_EQ(keyboard_on_two.connect(1, "a"), 0u);
    EXPECT_EQ(keyboard_on_two.connect(2, "b"), 1u);

    GamepadSlots no_keyboard(4, std::nullopt);
    for (uint32_t id = 1; id <= 4; ++id) EXPECT_EQ(no_keyboard.connect(id, std::to_string(id)), id - 1);
}

TEST(Input, GamepadsKeepTheirPlayersAcrossHotplug) {
    GamepadSlots slots(4, 0);
    EXPECT_EQ(slots.connect(1, "a"), 1u);
    EXPECT_EQ(slots.connect(2, "b"), 2u);
    EXPECT_EQ(slots.connect(3, "c"), 3u);
    // Unplugging one moves no other gamepad.
    EXPECT_EQ(slots.disconnect(2), 2u);
    EXPECT_EQ(slots.player_of(1), 1u);
    EXPECT_EQ(slots.player_of(3), 3u);
    // A new gamepad shares the keyboard's player rather than take the absent one's...
    EXPECT_EQ(slots.connect(4, "d"), 0u);
    // ...so it gets it back when it returns with a new SDL instance ID.
    EXPECT_EQ(slots.connect(9, "b"), 2u);

    // Once every player has had a gamepad, a new one takes an absent one's player.
    EXPECT_EQ(slots.disconnect(1), 1u);
    EXPECT_EQ(slots.connect(5, "e"), 1u);
    EXPECT_EQ(slots.connect(10, "a"), std::nullopt);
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
