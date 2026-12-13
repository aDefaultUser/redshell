#include "trial_results.hpp"

#include "race_timing.hpp"

#include <algorithm>

namespace native::trial_results {
namespace {

using grand_prix::Action;

// Logical ticks from the finish tick, as the Grand Prix results.
constexpr int resultsOpen = 202;
// Earliest accepted confirm on the results and record pages, and the ticks from that
// press to the next page. PAL also moves on by itself, while
// Retro Rewind holds the results page.
struct Edition {
    int resultsInput, recordsInput, toRecords, toChoice;
    int resultsTimeout, recordsTimeout;  // Page ages, or -1
};
constexpr Edition pal{16, 37, 16, 37, 615, 636}, retroRewind{12, 62, 12, 62, -1, -1};
// Every input on the choice page waits for this age, on both editions.
constexpr int choiceInput = 19;
// The pause and watching menus take input from age 18 and the end dialog from 16. A
// focus change blocks Confirm and Plus on its tick and the next.
constexpr int menuInput = 18, confirmInput = 16, moveBlock = 1;
// Continue lets the controls leave after 3 ticks and closes the menu after 17, or 15
// over a replay of the player's attempt. Another pause works the tick after it closes.
constexpr int resumeLeave = 3, resumeClose = 17, replayClose = 15;
// The race HUD leaves partway into the driven pause and returns as it leaves.
constexpr int hudHide = 8, hudShow = 6;
// A choice fades to black from press + 32 over 20 ticks, and its controls leave from
// + 34. The press requests the section at once. The menu over the race closes at + 48
// (+ 46 over a replay), when the end dialog or the choice page opens in its place. A
// reinitialised section (a restart) starts 53 ticks after the press, another 58 (56 for
// Quit from the pause). A menu takes over a tick after its page activates at section
// + 67, and a race scene starts at section + 71 so that GO follows at section + 480.
constexpr int acceptLeave = 34, fadeStart = 32, fadeTicks = 20, menuClose = 48, replayMenuClose = 46;
constexpr int restartHandoff = 53 + 71, raceHandoff = 58 + 71, pageHandoff = 58 + 68, menuHandoff = 58;
// The end dialog closes a tick before the menu would, and No reopens the watch menu 16
// ticks after the press.
constexpr int dialogClose = 47, noReturn = 16;
// A finished recording requests its section again and changes it this many ticks after
// the finish, fading out before it: 142 for a staff ghost, 268 for the player's attempt.
// Any menu over the replay closes 15 ticks after the finish.
constexpr int staffLoop = 142, replayLoop = 268, finishClose = 15;
// Retro Rewind accepts a pause 25 ticks after the race page opens (see grand_prix.cpp).
constexpr unsigned retroGridPause = 23;

}  // namespace

bool Records::add(unsigned ms, std::span<const unsigned> laps, unsigned driver, unsigned vehicle, unsigned rows) {
    const Entry run{ms, driver, vehicle, ++attempts};
    const bool best = times.empty() || ms < times.front().ms;
    const auto at = std::upper_bound(times.begin(), times.end(), ms, [](unsigned t, const Entry& e) { return t < e.ms; });
    times.insert(at, run);
    if (times.size() > rows) times.resize(rows);
    for (const unsigned lap : laps)
        if (!bestLap || lap < bestLap->ms) bestLap = Entry{lap, driver, vehicle, run.attempt};
    return best;
}

bool Flow::raceAudio() const {
    return handoffIn == 2 && (chosen == Exit::retry || chosen == Exit::restart || chosen == Exit::challenge ||
                              chosen == Exit::replay);
}

void Flow::finish() { finishAge = 0; }

void Flow::finishWatch() {
    finishAge = 0;
    // A choice already made keeps its own section. The choice page reached by quitting a
    // replay stays for the player.
    if (chosen != Exit::none || current.page == Page::choice) return;
    // Called before this tick's step, which counts the tick.
    if (current.page != Page::none && !busy) {
        busy = true;
        current.backward = true;
        leaveIn = resumeLeave - 1;
        schedule(Page::none, 0, finishClose);
    }
    const int loop = mode == Mode::replay ? replayLoop : staffLoop;
    leave(Exit::restart, loop + 71 + 1, loop - 58 + 1);
}

void Flow::open(Page page, int focus) {
    const unsigned fade = current.fade;
    current = {};
    current.page = page;
    current.focus = focus;
    current.fade = fade;
    if (rows(page)) current.states[focus].hover.state = grand_prix::Hover::State::selected;
    buttons = {};
    busy = false;
    sinceMove = -1;
    leaveIn = switchIn = -1;
}

void Flow::schedule(Page page, int focus, int ticks) {
    nextPage = page;
    nextFocus = focus;
    switchIn = ticks;
}

void Flow::advance() {
    auto& f = current;
    ++f.age;
    for (int i = 0; i < rowCount; ++i) {
        auto& b = f.states[i];
        if (i < rows(f.page)) b.hover.advance(i == f.focus, 6.f, 100.f, 92.f);
        b.loop = (b.loop + 1) % 199;
        if (b.selectIn >= 0) ++b.selectIn;
        if (b.ok >= 0) ++b.ok;
    }
    if (sinceMove >= 0) ++sinceMove;
    if (f.leave >= 0) ++f.leave;
    if (leaveIn >= 0 && leaveIn-- == 0) f.leave = 0;
    if (switchIn >= 0 && switchIn-- == 0) {
        if (nextPage == Page::none) {
            const unsigned fade = f.fade;
            f = {};
            f.fade = fade;
            busy = false;
        } else {
            open(nextPage, nextFocus);
        }
    }
}

void Flow::leave(Exit exit, int handoff, int fadeFrom) {
    busy = true;
    chosen = exit;
    handoffIn = handoff;
    fadeAge = -fadeFrom;
}

bool Flow::available(grand_prix::RaceState race) const {
    if (finished() || chosen != Exit::none || race.phase == race::Phase::finish) return false;
    // A replay's menu opens from the update after GO.
    if (mode != Mode::drive)
        return race.phase == race::Phase::racing && race.gridTick > port::cup::RaceTiming::raceStart;
    return retro ? race.phase >= race::Phase::grid && race.gridTick >= retroGridPause
                 : race.phase == race::Phase::racing;
}

Action Flow::resume(int close) {
    paused = false;
    busy = true;
    current.backward = true;
    leaveIn = resumeLeave - 1;
    schedule(Page::none, 0, close - 1);
    return Action::resume;
}

Action Flow::results(port::license::Edges edges) {
    auto& f = current;
    const auto& edition = retro ? retroRewind : pal;
    const bool first = f.page == Page::results;
    const int timeout = first ? edition.resultsTimeout : edition.recordsTimeout;
    if ((timeout >= 0 && f.age >= timeout) ||
        (edges.confirm && f.age >= (first ? edition.resultsInput : edition.recordsInput))) {
        busy = true;
        f.leave = 0;
        schedule(first ? Page::records : Page::choice, 0, (first ? edition.toRecords : edition.toChoice) - 1);
    }
    return Action::none;
}

Action Flow::choose(port::license::Edges edges, bool plus) {
    auto& f = current;
    const Page page = f.page;
    const int ready = page == Page::confirm ? confirmInput : page == Page::choice ? choiceInput : menuInput;
    if (f.age < ready) return Action::none;
    if (edges.move.y) {
        // The end dialog stops at Yes and No. The other menus wrap.
        const int count = rows(page);
        const int next = page == Page::confirm ? std::clamp(f.focus - edges.move.y, 0, count - 1)
                                               : (f.focus - edges.move.y + count) % count;
        if (next != f.focus) {
            f.focus = next;
            f.states[next].selectIn = 0;
            sinceMove = 0;
            return Action::move;
        }
    }
    if (sinceMove >= 0 && sinceMove <= moveBlock) return Action::none;
    if (page == Page::pause && plus) return resume(resumeClose);
    // Back does nothing, and the online row is not offered offline.
    if (!edges.confirm || (page == Page::choice && Row(f.focus) == Row::ranking)) return Action::none;
    auto& button = f.states[f.focus];
    button.selectIn = button.ok = 0;
    // A choice that requests a section. The menu over the race closes after closeAfter.
    auto accept = [&](Exit exit, int handoff, int closeAfter) {
        leaveIn = acceptLeave - 1;
        leave(exit, handoff, 0);
        if (closeAfter > 0) schedule(Page::none, 0, closeAfter - 1);
        return exit == Exit::menu ? Action::quit : Action::accept;
    };
    // A page in place of this one, with no section change.
    auto replace = [&](Page next, int focus, int ticks, bool backward, int leaving) {
        busy = true;
        f.backward = backward;
        leaveIn = leaving - 1;
        schedule(next, focus, ticks - 1);
        return Action::accept;
    };
    switch (page) {
        case Page::pause:
            switch (PauseRow(f.focus)) {
                case PauseRow::resume: return resume(resumeClose);
                case PauseRow::retry: return accept(Exit::restart, restartHandoff, menuClose);
                case PauseRow::course: return accept(Exit::courses, pageHandoff, menuClose);
                case PauseRow::character: return accept(Exit::characters, pageHandoff, menuClose);
                case PauseRow::quit: return accept(Exit::menu, menuHandoff, menuClose);
            }
            break;
        case Page::watch:
            switch (WatchRow(f.focus)) {
                case WatchRow::resume: return resume(resumeClose);
                case WatchRow::restart: return accept(Exit::restart, restartHandoff, menuClose);
                case WatchRow::challenge: return accept(Exit::challenge, raceHandoff, menuClose);
                case WatchRow::end: return replace(Page::confirm, 1, menuClose, false, acceptLeave);
            }
            break;
        case Page::confirm:
            if (f.focus == 1) return replace(Page::watch, int(WatchRow::end), noReturn, true, resumeLeave);
            return accept(Exit::courses, pageHandoff, dialogClose);
        case Page::replay:
            switch (ReplayRow(f.focus)) {
                case ReplayRow::resume: return resume(replayClose);
                case ReplayRow::restart: return accept(Exit::restart, restartHandoff, replayMenuClose);
                case ReplayRow::quit: return replace(Page::choice, 0, replayMenuClose, false, acceptLeave);
            }
            break;
        case Page::choice:
            switch (Row(f.focus)) {
                case Row::retry: return accept(Exit::retry, raceHandoff, 0);
                case Row::course: return accept(Exit::courses, pageHandoff, 0);
                case Row::character: return accept(Exit::characters, pageHandoff, 0);
                case Row::replay: return accept(Exit::replay, restartHandoff, 0);
                case Row::ranking: break;
                case Row::quit: return accept(Exit::menu, menuHandoff, 0);
            }
            break;
        case Page::none:
        case Page::results:
        case Page::records: break;
    }
    return Action::none;
}

Action Flow::step(Input input, grand_prix::RaceState race) {
    const bool plus = input.plus && !plusHeld;
    plusHeld = input.plus;
    bool press = false;
    if (mode != Mode::drive && available(race)) {
        press = (input.confirm && !openConfirm) || (input.plus && !openPlus);
        openConfirm = input.confirm;
        openPlus = input.plus;
    }
    if (handoffIn > 0) --handoffIn;
    if (chosen != Exit::none) ++fadeAge;
    auto action = Action::none;
    if (current.page != Page::none) {
        advance();
        const auto edges = buttons.poll(input);
        const bool pages = current.page == Page::results || current.page == Page::records;
        if (current.page != Page::none && !busy) action = pages ? results(edges) : choose(edges, plus);
    } else if (mode == Mode::drive && finished() && chosen == Exit::none && finishAge == resultsOpen) {
        open(Page::results, 0);
    } else if (!busy && available(race) && (mode == Mode::drive ? plus : press)) {
        open(mode == Mode::drive ? Page::pause : mode == Mode::watch ? Page::watch : Page::replay, 0);
        paused = mode == Mode::drive;
        action = Action::pause;
    }
    auto& f = current;
    const int black = chosen == Exit::none ? 0 : std::clamp(fadeAge - fadeStart + 1, 0, fadeTicks);
    f.fade = unsigned(255 * black / fadeTicks);
    const bool pauseShown = f.page == Page::pause && f.age >= hudHide && !(f.backward && f.leave >= hudShow);
    // A pause choice keeps the HUD hidden after its menu closes, until the next section.
    const bool chosenFromPause = paused && f.page == Page::none;
    const bool finishPages = f.page == Page::results || f.page == Page::records || f.page == Page::choice;
    f.hud = !(pauseShown || chosenFromPause || finishPages);
    if (finishAge >= 0) ++finishAge;
    return record(action);
}

Action Flow::record(Action action) {
    written = (written + 1) % 3;
    delayed[written] = current;
    return action;
}

}  // namespace native::trial_results
