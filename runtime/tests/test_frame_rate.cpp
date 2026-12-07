// The player's window title: rolling frame and retrace rates and their formatting.
#include <gtest/gtest.h>

#include "redshell/frame_rate.h"

using namespace redshell;

TEST(RateMeter, CountsEventsOverTheRollingWindow) {
    RateMeter meter(0.5);
    EXPECT_EQ(meter.rate(0.0), 0.0);
    for (int i = 0; i <= 50; ++i) meter.add(i * 0.02);  // 50 per second for a second
    EXPECT_NEAR(meter.rate(1.0), 50.0, 1e-6);
    // Half as fast for the next second: the old events leave the window.
    for (int i = 1; i <= 25; ++i) meter.add(1.0 + i * 0.04);
    EXPECT_NEAR(meter.rate(2.0), 25.0, 1e-6);
    // A stall: nothing within the window.
    EXPECT_EQ(meter.rate(3.0), 0.0);
}

TEST(RateMeter, MeasuresBetweenEventsAndCountsBatches) {
    RateMeter meter(0.5);
    meter.add(10.0, 0);  // a retrace without a new frame
    meter.add(10.1, 3);
    EXPECT_NEAR(meter.rate(10.15), 3 / 0.15, 1e-9);  // one sample: over the elapsed time
    meter.add(10.2, 2);
    EXPECT_NEAR(meter.rate(10.25), 2 / 0.1, 1e-9);
    // A steady 50 Hz reads exactly 50 wherever the window edge falls.
    RateMeter steady(0.5);
    for (int i = 0; i < 100; ++i) {
        steady.add(i * 0.02);
        if (i > 30) ASSERT_NEAR(steady.rate(i * 0.02 + 0.001), 50.0, 1e-6) << i;
    }
}

TEST(WindowTitle, ShowsFramesPerSecondAndSpeed) {
    EXPECT_EQ(format_title("Mario Kart Wii", 50.0, 50.0, 50.0), "RedShell | Mario Kart Wii | 50.0 FPS (100%)");
    EXPECT_EQ(format_title("Mario Kart Wii", 29.94, 45.0, 50.0), "RedShell | Mario Kart Wii | 29.9 FPS (90%)");
    EXPECT_EQ(format_title("", 60.0, 60.0, 59.94), "RedShell | 60.0 FPS (100%)");
    EXPECT_EQ(format_title("Game", 0.0, 0.0, 0.0), "RedShell | Game | 0.0 FPS (0%)");
    EXPECT_EQ(format_title("MarioKartWii", 60.0, 59.94, 59.94, 3), "RedShell | MarioKartWii | 60.0 FPS (100%) | 3x");
    EXPECT_EQ(format_title("MarioKartWii", 240.04, 59.94, 59.94, 3, 59.94),
              "RedShell | MarioKartWii | 240.0 FPS (59.9 Hz, 100%) | 3x");
    EXPECT_EQ(format_title("", 144.0, 30.0, 60.0, 1, 30.0), "RedShell | 144.0 FPS (30.0 Hz, 50%) | 1x");
}
