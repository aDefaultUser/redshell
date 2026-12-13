#pragma once

#include <array>
#include <filesystem>
#include <memory>
#include <optional>
#include <vector>

#include "archive.hpp"
#include "logic/navigation.hpp"
#include "race_grid.hpp"

namespace native::course {
struct CourseAssets;
}

namespace rkg {
struct Ghost;
}

namespace native::trial {
struct Recording;
struct RecordedInput;
}

namespace native::race {

struct RaceFrame;
struct Layers;

// Time Trials race the player alone or beside a recorded ghost, or watch the recording
// drive. No CPU drivers take part.
enum class Trial { none, solo, challenge, watch };

struct Selection {
    unsigned cup{}, driver{}, vehicle{1}, engineClass{}, race{}, variant{};
    bool automatic{};
    unsigned transmission{};
    bool mirror{}, mixedVehicles{};
    unsigned costume{};
    // Later cup races: the registered grid with new zero-based slots, and cup points in
    // registration order.
    std::optional<rider::Grid> previousGrid{};
    std::array<unsigned, 12> previousPoints{};
    Trial trial{Trial::none};
    // Recorded input for challenge and watch. When watching, driver, vehicle and drift
    // mode above come from its header.
    std::shared_ptr<const rkg::Ghost> ghost{};
    // An attempt of this session, used instead of ghost for its exact controls.
    std::shared_ptr<const trial::Recording> recording{};
};

// Racers in registration order: the player first, then twelve-kart CPU fields or a ghost.
constexpr unsigned racerCount(const Selection& selection) {
    switch (selection.trial) {
        case Trial::none: return 12;
        case Trial::challenge: return 2;
        case Trial::solo:
        case Trial::watch: break;
    }
    return 1;
}

enum class Phase { flyover, grid, countdown, racing, finish };

struct Status {
    Phase phase{Phase::flyover};
    unsigned tick{}, gridTick{}, elapsed{}, lap{1}, laps{3};
    int checkpoint{-1};
    unsigned countdown{}, elapsedMs{}, place{12};
    bool wrongWay{};
    float speed{};
    unsigned lastLapMs{};
};

// The context must be current from construction through destruction.
// Advance once per simulation tick, starting on the cup intro handoff.
class RaceScene {
public:
    RaceScene(const std::filesystem::path& files, const std::filesystem::path& mod, Selection selection);
    ~RaceScene();
    RaceScene(const RaceScene&) = delete;
    RaceScene& operator=(const RaceScene&) = delete;

    void advance(port::license::Input input);
    // Record held controls on a tick the race does not advance, such as a pause, so a press
    // made there is not read as a fresh trick on the next race tick.
    void hold(port::license::Input input);
    // Fractional renders interpolate the two submitted views and poses.
    Bytes render(float fraction = 0);
    const Status& status() const;
    // Audio events follow simulation timing before the two-frame display delay.
    const Status& logicalStatus() const;
    const RaceFrame& logicalFrame() const;
    const RaceFrame& frame() const;
    const course::CourseAssets& assets() const;
    Layers& layers();
    // Immediate one-tick audio event, before presentation delay.
    bool skippedIntro() const;
    // The unskipped flyover fades from the next tick, on the tick a skip would use.
    bool introEnding() const;
    bool finished() const;
    // The player's controls from grid tick trial::firstInputTick through the finish,
    // empty when the player does not drive.
    const std::vector<trial::RecordedInput>& playerInputs() const;
    // Split times of the player's completed laps.
    std::vector<unsigned> lapTimesMs() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

}  // namespace native::race
