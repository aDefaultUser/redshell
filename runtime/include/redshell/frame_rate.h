#pragma once

// Rolling event rates for the player's window title: displayed frames (GXCopyDisp)
// and VI retraces counted over the last `window` seconds of host time.

#include <cstdint>
#include <deque>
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

// "RedShell | <game> | 50.0 FPS (100%)": frames per second, and the guest's speed as
// a percentage of its nominal retrace rate. An empty `game` is left out.
std::string format_title(std::string_view game, double fps, double retrace_rate, double nominal_retrace_rate);

}  // namespace redshell
