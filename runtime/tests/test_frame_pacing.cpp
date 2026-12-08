// The player's present timing: --fps parsing, where interpolated presents fall between
// game frames, and the --fps N cadence across retraces.
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "redshell/frame_pacing.h"

using namespace redshell;

namespace {

constexpr double kRetrace = 1.0 / 60.0;

// The rate the player ends up with after its flags, in command line order.
PresentRate from_flags(const std::vector<std::string>& flags) {
    PresentRate rate;
    bool no_interpolate = false;
    for (const std::string& flag : flags) {
        if (flag == "--no-interpolate") {
            no_interpolate = true;
        } else {
            rate = parse_fps(flag).value();
        }
    }
    return resolve_present_rate(rate, no_interpolate, false);
}

// Present times over `retraces` 60 Hz retraces, paced as redshell_play paces them:
// each retrace first runs the game for `emulate` seconds, then presents until the
// next retrace is due, each present taking `cost`.
std::vector<double> simulate(uint32_t fps, uint32_t retraces, double emulate, double cost) {
    PresentSchedule schedule(fps);
    std::vector<double> presents;
    double now = 0;
    for (uint32_t r = 0; r < retraces; ++r) {
        now = std::max(now, r * kRetrace) + emulate;
        const double next_retrace = (r + 1) * kRetrace;
        double longest = 0;
        for (;;) {
            const double due = std::max(schedule.due(now), now);
            if (due + longest >= next_retrace) break;
            presents.push_back(due);
            now = due + cost;
            schedule.presented();
            longest = std::max(longest, cost);
        }
    }
    return presents;
}

}  // namespace

TEST(FramePacing, ParsesFpsValues) {
    const auto uncapped = parse_fps("uncapped"), native = parse_fps("native"), fixed = parse_fps("144");
    ASSERT_TRUE(uncapped && native && fixed);
    EXPECT_TRUE(uncapped->interpolate);
    EXPECT_EQ(uncapped->fps, 0u);
    EXPECT_FALSE(native->interpolate);
    EXPECT_TRUE(fixed->interpolate);
    EXPECT_EQ(fixed->fps, 144u);
    for (const char* bad : {"", "0", "-30", "+30", "60x", "fast", "99999999999"}) {
        EXPECT_FALSE(parse_fps(bad)) << bad;
    }
}

TEST(FramePacing, InterpolationFlagsWinInAnyOrder) {
    const PresentRate before = from_flags({"--no-interpolate", "120"});
    const PresentRate after = from_flags({"120", "--no-interpolate"});
    EXPECT_FALSE(before.interpolate);
    EXPECT_FALSE(after.interpolate);
    EXPECT_EQ(before.fps, after.fps);

    const PresentRate capped = from_flags({"native", "120"});
    EXPECT_TRUE(capped.interpolate);
    EXPECT_EQ(capped.fps, 120u);
    EXPECT_FALSE(resolve_present_rate(capped, false, true).interpolate);  // --unlocked
}

TEST(FramePacing, InterpolatedMotionNeverStepsBack) {
    // Game frames at 60 Hz, then 30 Hz, one late frame, a loading stall and 60 Hz again.
    std::vector<double> arrivals;
    double t = 0;
    for (int i = 0; i < 6; ++i) arrivals.push_back(t += kRetrace);
    for (int i = 0; i < 6; ++i) arrivals.push_back(t += 2 * kRetrace);
    arrivals.push_back(t += 3 * kRetrace);
    arrivals.push_back(t += 30 * kRetrace);
    for (int i = 0; i < 6; ++i) arrivals.push_back(t += kRetrace);

    // The presented pose in game frames: frame n - 1 + alpha while frame n is the newest.
    FrameTimeline timeline;
    double shown = -1;
    for (size_t n = 0; n < arrivals.size(); ++n) {
        const double gap = n ? arrivals[n] - arrivals[n - 1] : kRetrace;  // whole retraces here
        timeline.add_frame(arrivals[n], gap, 4 * kRetrace);
        const double end = n + 1 < arrivals.size() ? arrivals[n + 1] : arrivals[n] + kRetrace;
        if (timeline.interpolating()) {
            EXPECT_DOUBLE_EQ(timeline.alpha(arrivals[n]), 0.0) << n;  // where the last frame ended up
            EXPECT_NEAR(timeline.alpha(arrivals[n] + (arrivals[n] - arrivals[n - 1])), 1.0, 1e-9) << n;
        }
        for (int i = 0; i <= 40; ++i) {
            const double now = arrivals[n] + (end - arrivals[n]) * i / 40;
            const double frame = static_cast<double>(n);
            const double pose = timeline.interpolating() ? frame - 1 + timeline.alpha(now) : frame;
            EXPECT_GE(pose, shown) << "frame " << n << " at " << now;
            shown = pose;
        }
    }
    EXPECT_NEAR(shown, arrivals.size() - 1.0, 1e-9);  // caught up with the newest frame
}

TEST(FramePacing, JitteredFramesMoveAtASteadySpeed) {
    // One game frame per retrace, each finished anywhere from 2 to 12 ms into its retrace
    // interval (13 to 27 ms apart): every frame still moves at one frame per retrace.
    const double offsets[] = {0.012, 0.002, 0.010, 0.003, 0.012, 0.002, 0.007};
    FrameTimeline timeline;
    double shown = -1;
    for (size_t n = 0; n < std::size(offsets); ++n) {
        const double arrival = n * kRetrace + offsets[n];
        timeline.add_frame(arrival, kRetrace, 4 * kRetrace);
        if (n == 0) {
            EXPECT_FALSE(timeline.interpolating());
            continue;
        }
        EXPECT_NEAR(timeline.alpha(arrival + kRetrace / 2), 0.5, 1e-9) << n;
        const double end = n + 1 < std::size(offsets) ? (n + 1) * kRetrace + offsets[n + 1] : arrival + kRetrace;
        for (int i = 0; i <= 40; ++i) {
            const double pose = n - 1.0 + timeline.alpha(arrival + (end - arrival) * i / 40);
            EXPECT_GE(pose, shown) << "frame " << n;
            shown = pose;
        }
    }
    // A stall is still not interpolated, whatever span it is given.
    timeline.add_frame(std::size(offsets) * kRetrace + 0.5, kRetrace, 4 * kRetrace);
    EXPECT_FALSE(timeline.interpolating());
}

TEST(FramePacing, CappedRatesKeepAnEvenCadenceAcrossRetraces) {
    constexpr double kEmulate = 0.002, kCost = 0.0005;
    for (const uint32_t fps : {30u, 120u, 144u, 240u}) {
        const std::vector<double> presents = simulate(fps, 120, kEmulate, kCost);  // two seconds
        EXPECT_NEAR(static_cast<double>(presents.size()), 2.0 * fps, 2.0) << fps;
        // Each present is on its slot of one 1 / fps grid, at most a game run or a present late.
        const double step = 1.0 / fps;
        for (size_t i = 1; i < presents.size(); ++i) {
            EXPECT_NEAR(presents[i] - presents[i - 1], step, kEmulate + kCost + 1e-9) << fps << " at " << i;
        }
    }
}

TEST(FramePacing, CappedRatesHoldWhileTheGameTakesMostOfEachRetrace) {
    // Half of every retrace runs the game, and presents take 2 ms (room for 240 a second):
    // the slots that fall in the game's time are shown right after it, so the rate stays
    // at the cap.
    constexpr double kEmulate = 0.008, kCost = 0.002;
    for (const uint32_t fps : {120u, 144u}) {
        const std::vector<double> presents = simulate(fps, 120, kEmulate, kCost);
        EXPECT_NEAR(static_cast<double>(presents.size()), 2.0 * fps, 3.0) << fps;
        for (size_t i = 0; i < presents.size(); ++i) {
            EXPECT_GE(presents[i], presents[0] + static_cast<double>(i) / fps - 1e-9) << "early at " << i;
        }
    }
}

TEST(FramePacing, LatePresentsCatchUpAndStallsStartOver) {
    PresentSchedule schedule(100);
    EXPECT_DOUBLE_EQ(schedule.due(1.0), 1.0);
    schedule.presented();
    EXPECT_DOUBLE_EQ(schedule.due(1.004), 1.01);  // early: wait for the slot
    schedule.presented();
    // Two slots late: both are due at once, then the grid carries on.
    EXPECT_DOUBLE_EQ(schedule.due(1.035), 1.02);
    schedule.presented();
    EXPECT_DOUBLE_EQ(schedule.due(1.036), 1.03);
    schedule.presented();
    EXPECT_DOUBLE_EQ(schedule.due(1.037), 1.04);
    // A stall: no burst of a hundred presents, the grid starts over.
    EXPECT_DOUBLE_EQ(schedule.due(3.0), 3.0);

    PresentSchedule uncapped(0);
    EXPECT_DOUBLE_EQ(uncapped.due(2.25), 2.25);
}
