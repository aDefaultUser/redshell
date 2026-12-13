#pragma once

#include "logic/navigation.hpp"
#include "race/race_grid.hpp"
#include "race/race_scene.hpp"

#include <array>

// Offline Grand Prix pause, results, points and cup progression. Timings are
// logical ticks measured on the supplied PAL and Retro Rewind cups, through
// race finishes, pausing and quitting, and a full four-race Grand Prix. The
// display shows each tick two ticks later, like the menus and the race.
namespace native::grand_prix {

using port::license::Hover;
using port::license::Input;

inline constexpr unsigned fieldSize = 12, cupRaces = 4;
inline constexpr std::array<unsigned, fieldSize> placePoints{15, 12, 10, 8, 7, 6, 5, 4, 3, 2, 1, 0};

// Single-precision race clock after a number of racing updates, in milliseconds.
unsigned timerMs(unsigned frames);
// Time of a racer still on course when the human finishes: the clock scaled by
// total laps plus one over one-based completion, truncated, plus 17 ms.
unsigned estimateMs(unsigned timer, unsigned laps, float completion);

// One racer at the human's finish, in registration order with the player first.
struct Racer {
    unsigned finishMs{};  // Zero while still racing
    float completion{};   // One-based course completion
};

struct Standing {
    unsigned racer{}, timeMs{}, points{}, previous{}, total{};
    bool estimated{};
};
using Standings = std::array<Standing, fieldSize>;  // Finish order

Standings standings(const std::array<Racer, fieldSize>& field, unsigned timer, unsigned laps,
                    const std::array<unsigned, fieldSize>& previous);
// Cup order: descending total, the human before CPUs, then descending race points.
std::array<unsigned, fieldSize> ranking(const Standings& result);

// Keeps the registration grid across the cup. Each later race starts from the
// last finish order, and points stay indexed by registration order.
class Cup {
public:
    explicit Cup(const race::Selection& first) : current(first) {}
    const race::Selection& selection() const { return current; }
    bool lastRace() const { return current.race + 1 >= cupRaces; }
    void record(const rider::Grid& grid, const Standings& result);
    // The following race of the cup, after record.
    race::Selection next() const;
    void advance() { current = next(); }

private:
    race::Selection current;
    rider::Grid finishGrid{};
    std::array<unsigned, fieldSize> totals{};
};

enum class Page { none, pause, confirm, results, totals, choice };
// Accepted inputs and transitions, at most one per logical tick.
enum class Action { none, pause, resume, move, accept, quit };

struct Button {
    Hover hover;
    int selectIn = -1;  // Ticks since the label pulse started
    int ok = -1;        // Ticks since the click flash started
    unsigned loop{};    // Border pattern clock
};

// One logical tick of overlay state. Drawing reads it and never writes it.
struct Frame {
    Page page = Page::none;
    int age{};        // Ticks since the page activated
    int leave = -1;   // Ticks since its controls started to leave
    bool backward{};  // Controls leave toward the right
    int focus{};
    unsigned buttons{};
    std::array<Button, 3> states{};
    unsigned fade{};  // Black over the whole display
    bool hud = true;
    bool lastRace{};
};

struct RaceState {
    race::Phase phase{};
    unsigned gridTick{};
};

class Flow {
public:
    Flow(const race::Selection& first, bool retro)
        : cup(first), retro(retro), trial(first.trial != race::Trial::none) {}

    // Once per logical tick, after the race updated or held.
    Action step(Input input, RaceState race);
    // On the tick the human crosses the finish line, before step.
    void finish(const rider::Grid& grid, const std::array<Racer, fieldSize>& field, unsigned timer, unsigned laps);
    // A Time Trial finish has no standings. trial_results::Flow takes over its pages.
    void finishTrial() { finishAge = 0; }

    bool holding() const { return paused; }
    bool finished() const { return finishAge >= 0; }
    // Player input reaches the race only while racing.
    bool driving() const { return !paused && !finished(); }
    // True on the tick the next race of the cup starts its flyover.
    bool startRace() const { return raceIn == 0; }
    // True on the tick the main menu takes over.
    bool toMenu() const { return menuIn == 0; }
    const Cup& cupState() const { return cup; }
    const race::Selection& selection() const { return cup.selection(); }
    const Standings& result() const { return last; }
    const std::array<unsigned, fieldSize>& order() const { return cupOrder; }
    const Frame& logical() const { return current; }
    const Frame& displayed() const { return delayed[(written + 1) % 3]; }
    const Frame& upcoming() const { return delayed[(written + 2) % 3]; }

private:
    Cup cup;
    bool retro, trial;
    Frame current;
    std::array<Frame, 3> delayed{};
    unsigned written{};
    port::license::Buttons buttons;
    bool plusHeld = true, paused{}, busy{};
    // Countdowns in ticks, -1 when idle.
    int finishAge = -1, leaveIn = -1, switchIn = -1, raceIn = -1, menuIn = -1, fadeAge = -1;
    Page nextPage{};
    int nextFocus{};
    Standings last{};
    std::array<unsigned, fieldSize> cupOrder{};

    void open(Page page, int focus);
    void schedule(Page page, int focus, int ticks);
    void advance();
    Action choose(port::license::Edges edges, bool plus);
    Action record(Action action);
};

}  // namespace native::grand_prix
