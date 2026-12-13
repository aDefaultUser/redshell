#pragma once

#include "grand_prix.hpp"

#include <array>
#include <optional>
#include <span>
#include <vector>

// Offline Time Trial overlays: the pause of a driven attempt 0x19, the menus over a
// watched staff ghost 0x1F (with its end dialog 0x2C) and over a replay of the player's
// own attempt 0x39, then after the finish the results 0x2D, the record list 0x2E and the
// choice page 0x21, and the section each choice requests. Ticks are logical and measured
// on the supplied PAL and Retro Rewind trials, through saved input, results and a
// repeatable staff replay. The display shows each tick two ticks later, like the Grand
// Prix pages.
namespace native::trial_results {

using grand_prix::Button;
using port::license::Input;

// What the player does in this race: drive an attempt, watch a staff ghost or replay
// their own finished attempt.
enum class Mode { drive, watch, replay };
enum class Page { none, pause, watch, replay, confirm, results, records, choice };
// Rows from the top of each menu. Check Rankings, Retro WFC on Retro Rewind, is online
// only and inert.
enum class Row { retry, course, character, replay, ranking, quit };
enum class PauseRow { resume, retry, course, character, quit };
enum class WatchRow { resume, restart, challenge, end };
enum class ReplayRow { resume, restart, quit };
inline constexpr int rowCount = 6;
constexpr int rows(Page page) {
    switch (page) {
        case Page::pause: return 5;
        case Page::watch: return 4;
        case Page::replay: return 3;
        case Page::confirm: return 2;
        case Page::choice: return rowCount;
        default: return 0;
    }
}
// What follows once the chosen section starts. Retry races the attempt just finished,
// restart runs this same race again (a pause Retry, a restarted or finished replay) and
// challenge races a watched staff ghost with the player's own setup.
enum class Exit { none, retry, restart, challenge, courses, characters, replay, menu };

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
    int leave = -1;   // Ticks since its controls started to leave
    bool backward{};  // Controls leave toward the right
    int focus{};
    std::array<Button, rowCount> states{};
    unsigned fade{};  // Black over the whole display
    bool hud = true;
};

class Flow {
public:
    explicit Flow(bool retro, Mode mode = Mode::drive) : retro(retro), mode(mode) {}

    // On the tick the player finishes an attempt, before step.
    void finish();
    // A watched recording has no results. It starts again as the original's replays loop.
    void finishWatch();
    // Once per logical tick after the race updated or held.
    grand_prix::Action step(Input input, grand_prix::RaceState race);

    bool finished() const { return finishAge >= 0; }
    // The driven pause holds the race from the tick after it opens through the resume
    // tick, and on until a chosen section takes over. Watching never holds.
    bool holding() const { return paused; }
    // Player input reaches the race only while an attempt is racing.
    bool driving() const { return mode == Mode::drive && !paused && !finished(); }
    // The chosen destination, on the tick it takes over from the race.
    Exit exit() const { return handoffIn == 0 ? chosen : Exit::none; }
    // The destination chosen so far, before it takes over.
    Exit choice() const { return chosen; }
    // Race audio begins two ticks before the next race scene, as after the menus.
    bool raceAudio() const;
    const Frame& logical() const { return current; }
    const Frame& displayed() const { return delayed[(written + 1) % 3]; }
    const Frame& upcoming() const { return delayed[(written + 2) % 3]; }

private:
    bool retro;
    Mode mode;
    Frame current;
    std::array<Frame, 3> delayed{};
    unsigned written{};
    port::license::Buttons buttons;
    // Pause opening edges. Plus starts held so a press carried into the race does not
    // pause. A replay's menu sees a button already down when it first becomes available.
    bool plusHeld = true, openConfirm{}, openPlus{};
    bool paused{}, busy{};
    // Countdowns in ticks, -1 when idle. sinceMove counts from the last focus change.
    int finishAge = -1, switchIn = -1, leaveIn = -1, handoffIn = -1, fadeAge = -1, sinceMove = -1;
    Page nextPage{};
    int nextFocus{};
    Exit chosen{};

    void open(Page page, int focus);
    void schedule(Page page, int focus, int ticks);
    void advance();
    void leave(Exit exit, int handoff, int fadeFrom);
    bool available(grand_prix::RaceState race) const;
    grand_prix::Action openMenu(Input input, bool plus, grand_prix::RaceState race);
    grand_prix::Action choose(port::license::Edges edges, bool plus);
    grand_prix::Action results(port::license::Edges edges);
    grand_prix::Action resume(int close);
    grand_prix::Action record(grand_prix::Action action);
};

}  // namespace native::trial_results
