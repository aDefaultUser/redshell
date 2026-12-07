// Host input: button names, scripted presses and the controller bit layouts.
// The PAD/WPAD/KPAD handlers are exercised in test_hle_devices.cpp.
#include <gtest/gtest.h>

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
