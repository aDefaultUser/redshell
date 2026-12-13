#pragma once

#include "logic/navigation.hpp"
#include "race/race_grid.hpp"
#include "race/race_scene.hpp"

#include <array>
#include <utility>
#include <vector>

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

struct Course {
    unsigned cup{}, race{}, variant{};
    bool operator==(const Course&) const = default;
};

// The races of a Grand Prix cup, or of a VS series that sets its own length and either
// lists each race's course or leaves every later course to the menus.
struct Plan {
    unsigned races = cupRaces;
    std::vector<Course> courses;  // By race when not empty. Otherwise the cup's races in turn.
    bool chooseCourse{};          // Next returns to the course choice
    bool teams{};                 // A team totals page follows the totals
    // Battle rounds: results show scores, Red and Blue teams, the course list repeats, and the
    // rounds end when a side has won wins rounds (Cup::recordBattle).
    bool battle{};
    unsigned wins{};
};

// Keeps the registration grid across the cup. Each later race starts from the
// last finish order, and points stay indexed by registration order.
class Cup {
public:
    explicit Cup(const race::Selection& first, Plan plan = {})
        : current(first), schedule(std::move(plan)), roundWins(first.previousWins) {}
    const race::Selection& selection() const { return current; }
    const Plan& plan() const { return schedule; }
    bool lastRace() const { return champion() >= 0 || current.round + 1 >= schedule.races; }
    void record(const rider::Grid& grid, const Standings& result);
    // A battle round's standings and its winning side (red 0 or blue 1 with teams, otherwise
    // the entrant; -1 for a tie, which wins nothing). The battle ends after the round that
    // gives a side the plan's wins.
    void recordBattle(const rider::Grid& grid, const Standings& result, int winner);
    // Battle round wins by side, this round included once recorded.
    const std::array<unsigned, fieldSize>& wins() const { return roundWins; }
    // The side that won the battle, or -1 while undecided.
    int champion() const { return winnerSide; }
    // The following race of the cup, after record.
    race::Selection next() const;
    void advance() { current = next(); }

private:
    race::Selection current;
    Plan schedule;
    rider::Grid finishGrid{};
    std::array<unsigned, fieldSize> totals{};
    std::array<unsigned, fieldSize> roundWins{};
    int winnerSide = -1;
};

enum class Page { none, pause, confirm, results, totals, teams, choice };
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
    Flow(const race::Selection& first, bool retro, Plan plan = {})
        : cup(first, std::move(plan)), retro(retro), trial(first.trial != race::Trial::none) {}

    // Once per logical tick, after the race updated or held.
    Action step(Input input, RaceState race);
    // On the tick the human crosses the finish line, before step.
    void finish(const rider::Grid& grid, const std::array<Racer, fieldSize>& field, unsigned timer, unsigned laps);
    // A Time Trial finish has no standings. trial_results::Flow takes over its pages.
    void finishTrial() { finishAge = 0; }
    // On the update a battle round reaches its time limit: controls stop and the results
    // open battleResultsOpen ticks later. Pause stays closed from here.
    void endBattle() { finishAge = 0; }
    // Once, on the update the round stops scoring (the limit, or later for Coin Runners) and
    // before its results open, with each entrant's final score and the round's winning side.
    // Standings follow the scores, ties in registration order.
    void scoreBattle(const rider::Grid& grid, const std::array<int, fieldSize>& scores, int winner);
    bool battleScored() const { return scored; }

    bool holding() const { return paused; }
    bool finished() const { return finishAge >= 0; }
    // Player input reaches the race only while racing.
    bool driving() const { return !paused && !finished(); }
    // True on the tick the next race of the cup starts its flyover.
    bool startRace() const { return raceIn == 0; }
    // True on the tick the main menu takes over.
    bool toMenu() const { return menuIn == 0 && !chooseNext; }
    // True on the tick the menus take over to choose the next race's course, which then
    // starts from cupState().next().
    bool toCourses() const { return menuIn == 0 && chooseNext; }
    // From the Next that asks for the next course until the menus take over.
    bool choosingCourse() const { return chooseNext; }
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
    bool plusHeld = true, paused{}, busy{}, chooseNext{}, scored{};
    // Countdowns in ticks, -1 when idle. sinceMove counts from the last focus change.
    int finishAge = -1, leaveIn = -1, switchIn = -1, raceIn = -1, menuIn = -1, fadeAge = -1, sinceMove = -1;
    Page nextPage{};
    int nextFocus{};
    Standings last{};
    std::array<unsigned, fieldSize> cupOrder{};

    void open(Page page, int focus);
    // Finish ticks before the first results page.
    int opensResults() const;
    void schedule(Page page, int focus, int ticks);
    void advance();
    Action choose(port::license::Edges edges, bool plus);
    Action record(Action action);
};

}  // namespace native::grand_prix
