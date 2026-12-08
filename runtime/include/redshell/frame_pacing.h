#pragma once

// When the player presents frames between VI retraces: how --fps, --no-interpolate and
// --unlocked combine, where each present falls between the game's last two frames, and
// an even --fps N cadence that carries over from one retrace to the next. Times are in
// seconds of host time.

#include <cstdint>
#include <optional>
#include <string_view>

namespace redshell {

// Interpolated frames, as many as possible (fps 0) or `fps` per second; without
// interpolation, the game's own frames once per retrace.
struct PresentRate {
    bool interpolate = true;
    uint32_t fps = 0;
};

// An --fps value: "uncapped", "native" or a whole number of frames per second (1 or more).
std::optional<PresentRate> parse_fps(std::string_view text);

// `rate` with --no-interpolate and --unlocked (no paced retraces to fill) applied; the
// flags win whatever their order on the command line.
PresentRate resolve_present_rate(PresentRate rate, bool no_interpolate, bool unlocked);

// Where presents fall between the game's frames. A frame that completes at time T with
// a span S is shown over [T, T + S) moving from the previous frame (alpha 0, where the
// last span ended) to itself (alpha 1), then held: presented motion lags one game frame
// and never steps back.
class FrameTimeline {
public:
    // A new game frame completed at `time` (non-decreasing), moving over `span` seconds:
    // a steady figure such as the retraces since the previous frame, so that jitter in
    // when the game finishes its frames does not change the speed of the motion. Frames
    // more than `max_gap` after the previous one (a stall, loading) are not interpolated.
    void add_frame(double time, double span, double max_gap);
    // Whether the newest frame has a previous one to move from.
    bool interpolating() const { return span_ > 0; }
    // From 0 (the previous frame) to 1 (the newest) at `now`; 1 when not interpolating.
    double alpha(double now) const;

private:
    std::optional<double> newest_;
    double span_ = 0;
};

// Present times every 1 / fps seconds on one grid across retraces (fps 0: whenever asked).
class PresentSchedule {
public:
    explicit PresentSchedule(uint32_t fps) : step_(fps ? 1.0 / fps : 0.0) {}
    // When the next present is due. Late presents (the game ran over their slots) are
    // due at once until the schedule is back on its grid, so the rate stays at fps;
    // after a stall (a tenth of a second behind) the grid starts over from `now`.
    double due(double now);
    // The due present was shown: the next one is a step later on the grid.
    void presented();

private:
    double step_;
    std::optional<double> next_;
};

}  // namespace redshell
