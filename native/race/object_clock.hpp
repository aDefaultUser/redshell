#pragma once

#include <cstdint>

namespace native::course {

// The clocks of course objects on one simulated update. Each scene update runs RaceInfo_update
// (805331B4), then every object update (8082A8F4), then the karts, so a tick's collision queries
// and its drawing see the objects after this update. Draws and pauses never advance it.
struct ObjectClock {
    static constexpr std::int32_t raceStage = 240;  // the race timer at GO

    // Object updates since the scene began, this one included. Objects update on every simulated
    // update from the first flyover update, through the intro and the grid, but not in the black
    // frames between sections.
    std::uint32_t updates{};
    // RaceManager+0x20: zero until the countdown starts, then max(0, gridTick - 171), so it is
    // recorded input index + 1 and reaches 240 at GO (grid tick 411, input 239).
    std::int32_t raceTimer{};

    bool racing() const { return raceTimer >= raceStage; }
};

}  // namespace native::course
