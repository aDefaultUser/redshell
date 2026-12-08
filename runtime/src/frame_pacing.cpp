#include "redshell/frame_pacing.h"

#include <algorithm>
#include <charconv>

namespace redshell {
namespace {

// Presents further behind their slot than this restart the schedule instead of catching up.
constexpr double kMaxLag = 0.1;

}  // namespace

std::optional<PresentRate> parse_fps(std::string_view text) {
    if (text == "uncapped") return PresentRate{.interpolate = true, .fps = 0};
    if (text == "native") return PresentRate{.interpolate = false, .fps = 0};
    uint32_t fps = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), fps);
    if (text.empty() || error != std::errc{} || end != text.data() + text.size() || fps == 0) return std::nullopt;
    return PresentRate{.interpolate = true, .fps = fps};
}

PresentRate resolve_present_rate(PresentRate rate, bool no_interpolate, bool unlocked) {
    if (no_interpolate || unlocked) rate.interpolate = false;
    if (!rate.interpolate) rate.fps = 0;  // one present per retrace
    return rate;
}

void FrameTimeline::add_frame(double time, double span, double max_gap) {
    const double gap = newest_ ? time - *newest_ : 0.0;
    span_ = newest_ && gap <= max_gap ? std::max(span, 0.0) : 0.0;
    newest_ = time;
}

double FrameTimeline::alpha(double now) const {
    if (span_ <= 0) return 1.0;
    return std::clamp((now - *newest_) / span_, 0.0, 1.0);
}

double PresentSchedule::due(double now) {
    if (step_ <= 0) return now;
    if (!next_ || now - *next_ > kMaxLag) next_ = now;
    return *next_;
}

void PresentSchedule::presented() {
    if (next_) *next_ += step_;
}

}  // namespace redshell
