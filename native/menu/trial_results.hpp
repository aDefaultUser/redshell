#pragma once

#include "grand_prix.hpp"

#include <array>
#include <optional>
#include <span>
#include <vector>

// Offline Time Trials after the finish: results 0x2D, the record list 0x2E and the
// choice page 0x21, then the section the choice requests. Ticks are logical and
// measured on the supplied PAL and Retro Rewind trials, through saved input,
// results and a repeatable staff replay. The display shows each tick two ticks
// later, like the Grand Prix pages.
namespace native::trial_results {

using grand_prix::Button;
using port::license::Input;

enum class Page { none, results, records, choice };
// Choice rows from the top. Check Rankings, Retro WFC on Retro Rewind, is online only and inert.
enum class Row { retry, course, character, replay, ranking, quit };
inline constexpr int rowCount = 6;
// What follows the choice once its section starts. Loop repeats a finished watch.
enum class Exit { none, retry, courses, characters, replay, menu, loop };

// Session records of one course, class and track version. Nothing is saved.
struct Entry {
    unsigned ms{}, driver{}, vehicle{}, attempt{};
};
struct Records {
    std::vector<Entry> times;  // Fastest first, the earlier attempt first on a tie
    std::optional<Entry> bestLap;
    unsigned attempts{};
    // Add a finished attempt, keeping rows times. True for a new best time.
    bool add(unsigned ms, std::span<const unsigned> laps, unsigned driver, unsigned vehicle, unsigned rows);
};

// What the finish pages show for the attempt just driven.
struct Summary {
    unsigned ms{};
    std::vector<unsigned> lapsMs;
    bool newRecord{};
    unsigned attempt{};
    Records records;
};

struct Frame {
    Page page = Page::none;
    int age{};
    int leave = -1;  // Ticks since its controls started to leave
    int focus{};
    std::array<Button, rowCount> states{};
    unsigned fade{};  // Black over the whole display
    bool hud = true;
};

class Flow {
public:
    explicit Flow(bool retro) : retro(retro) {}

    // On the tick the player finishes an attempt, before step.
    void finish();
    // A watched recording has no results. It starts again as the original's replay loops.
    void finishWatch();
    // Once per logical tick after the race updated.
    grand_prix::Action step(Input input);

    bool finished() const { return finishAge >= 0; }
    // The chosen destination, on the tick it takes over from the race.
    Exit exit() const { return handoffIn == 0 ? chosen : Exit::none; }
    // The destination chosen so far, before it takes over.
    Exit choice() const { return chosen; }
    // Race audio begins two ticks before the next race scene, as after the menus.
    bool raceAudio() const {
        return handoffIn == 2 && (chosen == Exit::retry || chosen == Exit::replay || chosen == Exit::loop);
    }
    const Frame& logical() const { return current; }
    const Frame& displayed() const { return delayed[(written + 1) % 3]; }
    const Frame& upcoming() const { return delayed[(written + 2) % 3]; }

private:
    bool retro;
    Frame current;
    std::array<Frame, 3> delayed{};
    unsigned written{};
    port::license::Buttons buttons;
    bool busy{};
    // Countdowns in ticks, -1 when idle.
    int finishAge = -1, switchIn = -1, leaveIn = -1, handoffIn = -1, fadeAge = -1;
    Page nextPage{};
    Exit chosen{};

    void open(Page page);
    void leave(Exit exit, int handoff, int fadeFrom);
    grand_prix::Action choose(port::license::Edges edges);
    grand_prix::Action record(grand_prix::Action action);
};

}  // namespace native::trial_results
