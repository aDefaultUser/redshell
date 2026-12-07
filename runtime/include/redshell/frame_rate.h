#pragma once

// Rolling event rates for the player's window title: displayed frames (GXCopyDisp)
// and VI retraces counted over the last `window` seconds of host time.

#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>

namespace redshell {

class RateMeter {
public:
    explicit RateMeter(double window_seconds = 0.5) : window_(window_seconds) {}

    // Records `count` events at host time `now` (seconds, non-decreasing).
    void add(double now, uint32_t count = 1);
    // Events per second within the window ending at `now`, measured between the first
    // and last events in it; 0 once no event is left in the window.
    double rate(double now);

private:
    void expire(double now);

    double window_;
    double start_ = -1;
    struct Sample {
        double time;
        uint32_t count;
    };
    std::deque<Sample> samples_;
};

// "RedShell | <game> | 50.0 FPS (100%) | 3x": frames per second, the guest's speed as a
// percentage of its nominal retrace rate and the internal resolution scale. With frame
// interpolation, `game_fps` (the game's own frame rate) joins the speed:
// "RedShell | <game> | 240.0 FPS (60.0 Hz, 100%) | 3x". An empty `game` and a zero
// `scale` are left out.
std::string format_title(std::string_view game, double fps, double retrace_rate, double nominal_retrace_rate,
                         uint32_t scale = 0, std::optional<double> game_fps = std::nullopt);

}  // namespace redshell
