#pragma once

#include <array>
#include <cstdint>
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

namespace native::battle {
struct RoundResult;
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

// Offline battles. A battle selection's cup and race name its arena within the stage group.
enum class Battle : std::uint8_t { none, balloon, coin };
constexpr unsigned battleGroupSize(bool retro) { return retro ? 4 : 5; }

// The player's own racer and handling, kept while a recording drives in their place.
struct Setup {
    unsigned driver{}, vehicle{1}, costume{}, transmission{};
    bool automatic{};
};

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
    // Battle round wins so far by side: red 0 and blue 1 with teams, otherwise by entrant.
    std::array<unsigned, 12> previousWins{};
    Trial trial{Trial::none};
    // Race of the cup or series, zero first, and the length of a VS series (zero otherwise).
    unsigned round{}, seriesRaces{};
    // CPU skill from 0 to 2. Grand Prix CPUs take the engine class instead.
    std::optional<unsigned> cpuMode{};
    rider::Vehicles cpuVehicles{rider::Vehicles::byClass};
    // Recorded input for challenge and watch. When watching, driver, vehicle and drift
    // mode above come from its header.
    std::shared_ptr<const rkg::Ghost> ghost{};
    // An attempt of this session, used instead of ghost for its exact controls.
    std::shared_ptr<const trial::Recording> recording{};
    // While watching a staff ghost: the setup the player chose, for Start Race.
    std::optional<Setup> player{};
    // A VS team series. Registration slots alternate teams, the player's first (series::team).
    bool teams{};
    // Retro Rewind's Thundercloud Type (setting 0x6a003): 0 Mega, 1 the regular strike.
    unsigned cloudType{};
    // Retro Rewind's Brake Drift setting (0x63000 set to 1), which 200cc and 500cc do not need.
    bool brakeDrift{};
    // Battle rounds: the game and the round's seed for spawns, arena CPUs, coins and item draws.
    // Battle teams use `teams` with the same alternating slots.
    Battle battle{Battle::none};
    std::uint64_t seed{1};
    // The VS or Battle rules' Items option in display order: 0 Recommended (Retro Rewind Balanced),
    // 1 Frantic (Aggressive), 2 Basic (Strategic), 3 None (VS only). Grand Prix and Time Trials ignore it.
    unsigned itemSetting{};
};

// The item tables a race draws from and the item mode applied to them (ItemSlotData setup
// 0x807BAF48 and 0x807BBB00, mode RaceConfig+0xb80 read by 0x807BA9D8). Grand Prix uses tables 0
// for the player and 1 for CPUs, a VS series 2 and 3, Balloon Battle 6 and 7, Coin Runners 8 and 9.
// VS rows are remapped by player count (0x807BAD20), which keeps all twelve places of these races.
// With None no item box of any kind is created or launched (0x80826E8C, 0x8076D64C).
struct ItemSetup {
    unsigned humanTable{}, cpuTable{1}, mode{};
    bool boxes{true};
};
constexpr ItemSetup itemSetup(const Selection& selection) {
    const unsigned mode = selection.itemSetting < 3 ? selection.itemSetting : 0;
    if (selection.battle != Battle::none) {
        const bool coin = selection.battle == Battle::coin;
        return {coin ? 8u : 6u, coin ? 9u : 7u, mode};
    }
    if (selection.seriesRaces && selection.trial == Trial::none) return {2, 3, mode, selection.itemSetting != 3};
    return {};
}

constexpr unsigned battleArena(const Selection& selection, bool retro) {
    return selection.cup * battleGroupSize(retro) + selection.race;
}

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
    // Retro Rewind checkpoint music flags of the gate the player first crossed forward on this update.
    unsigned musicFlags{};
    // A battle round's clock: the time left, and whether the limit was reached. Coin Runners
    // keeps scoring for a few updates past the limit; scoresFinal is set from the update the
    // round stopped scoring, when battleResult is final.
    unsigned remainingMs{};
    bool timeUp{}, scoresFinal{};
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
    // A battle round's scores and winner so far. Battle selections only.
    battle::RoundResult battleResult() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

}  // namespace native::race
