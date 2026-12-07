#include "redshell/frame_rate.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace redshell {

void RateMeter::add(double now, uint32_t count) {
    if (start_ < 0) start_ = now;
    if (count != 0) samples_.push_back({now, count});
    expire(now);
}

double RateMeter::rate(double now) {
    if (start_ < 0) return 0;
    expire(now);
    if (samples_.empty()) return 0;
    uint64_t events = 0;
    for (const Sample& sample : samples_) events += sample.count;
    // Events after the first per second between the first and the last: steady
    // rates come out exact instead of jumping by one event per window.
    const double span = samples_.back().time - samples_.front().time;
    if (samples_.size() >= 2 && span > 0) return static_cast<double>(events - samples_.front().count) / span;
    const double elapsed = std::min(window_, now - start_);
    return elapsed > 0 ? static_cast<double>(events) / elapsed : 0;
}

void RateMeter::expire(double now) {
    while (!samples_.empty() && samples_.front().time <= now - window_) samples_.pop_front();
}

std::string format_title(std::string_view game, double fps, double retrace_rate, double nominal_retrace_rate,
                         uint32_t scale, std::optional<double> game_fps) {
    const double speed = nominal_retrace_rate > 0 ? 100.0 * retrace_rate / nominal_retrace_rate : 0.0;
    char rates[96];
    if (game_fps) {
        std::snprintf(rates, sizeof rates, "%.1f FPS (%.1f Hz, %.0f%%)", fps, *game_fps, std::round(speed));
    } else {
        std::snprintf(rates, sizeof rates, "%.1f FPS (%.0f%%)", fps, std::round(speed));
    }
    std::string title = "RedShell";
    if (!game.empty()) title.append(" | ").append(game);
    title.append(" | ").append(rates);
    if (scale != 0) title.append(" | ").append(std::to_string(scale)).append("x");
    return title;
}

}  // namespace redshell
