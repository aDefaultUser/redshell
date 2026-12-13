#pragma once

#include <algorithm>

namespace port::cup {

// One simulation update per tick. The camera's opening duration excludes its
// final held shot. The black frames before the grid have no simulation step.
struct RaceTiming {
    static constexpr unsigned firstSkip = 60, fadeTicks = 20, finalShot = 23;
    static constexpr unsigned countdownStart = 171, raceStart = countdownStart + 240;
    unsigned frame{};

    // Begin on the first flyover update. From the next tick on, call step
    // once per tick, including during the black frames between sections.
    constexpr void begin(unsigned duration, unsigned gap = 2) {
        frame = 0;
        fadeStart = duration;
        sectionGap = gap;
        held = false;
    }

    constexpr bool step(bool confirm) {
        ++frame;
        const bool skipped = frame >= firstSkip && frame < fadeStart && confirm && !held;
        if (skipped) fadeStart = frame + 1;
        held = confirm;
        return skipped;
    }

    // The next step begins the opening fade, after a skip or at the natural end.
    constexpr bool fadesNext() const { return frame + 1 == fadeStart; }
    constexpr bool opening() const { return frame < gridStart(); }
    constexpr bool update() const { return !opening() || frame < gridStart() - sectionGap; }
    constexpr int gridTick() const { return opening() ? -1 : int(frame - gridStart()); }
    constexpr bool countdown() const { return gridTick() >= int(countdownStart) && !racing(); }
    constexpr bool racing() const { return gridTick() >= int(raceStart); }

    constexpr unsigned fadeAlpha() const {
        if (opening() && frame >= fadeStart) return std::min(frame - fadeStart, fadeTicks) * 255 / fadeTicks;
        const unsigned age = opening() ? frame : frame - gridStart();
        return 255 - std::min(age, fadeTicks) * 255 / fadeTicks;
    }

private:
    unsigned fadeStart{}, sectionGap{};
    bool held{};

    constexpr unsigned gridStart() const { return fadeStart ? fadeStart + finalShot + sectionGap : 0; }
};

}  // namespace port::cup
