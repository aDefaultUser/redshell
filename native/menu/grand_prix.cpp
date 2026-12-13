#include "grand_prix.hpp"

#include <algorithm>
#include <numeric>
#include <stdexcept>

namespace native::grand_prix {
namespace {

// Logical ticks. Results pages count from the finish tick and the human's
// first press at offset 342 from the first finished tick.
constexpr int resultsOpen = 202, resultsInput = 141, resultsTimeout = 740;
// A battle's first results page activates 201 ticks after the time limit (battle
// OBSERVATIONS.md, "Round end", both editions).
constexpr int battleResultsOpen = 201;
constexpr int totalsInput = 63, totalsTimeout = 666, pageSwitch = 67;
// Pause pages accept input from these page ages. The quit dialog opens after
// the Quit click, and its No closes it while the race resumes.
constexpr int pauseInput = 15, confirmInput = 16, choiceInput = 15;
// On the pause and its quit dialog a focus change blocks Confirm and Plus on its tick
// and the next. A direction against an end does not move or block.
constexpr int moveBlock = 1;
constexpr int pauseToConfirm = 45, choiceToConfirm = 46, confirmToChoice = 16;
constexpr int resumeLeave = 3, resumeClose = 14, noClose = 16;
// A section request fades to black and the next section starts after it. The
// main menu takes over one tick after the observed menu page activation, which
// aligns its first visible fade with the pause-quit recordings.
constexpr int acceptLeave = 34, fadeStart = 32, fadeTicks = 20, menuReturn = 58;
// Next Race to the first flyover update of the following race.
constexpr int nextRacePal = 68, nextRaceRetro = 69;
// Pause page age hiding the race HUD, and leaving ticks before it shows again.
constexpr int hudHide = 8, hudShow = 6;
// Retro Rewind accepts a pause 25 ticks after the race page opens, which is
// two ticks before the first grid update (both editions reach GO 413 ticks
// after the page opens and 411 after the grid starts).
constexpr unsigned retroGridPause = 23;

}  // namespace

unsigned timerMs(unsigned frames) {
    constexpr float frameMilliseconds = 1000.f / 59.94f;
    const float time = float(frames) * frameMilliseconds;
    return time >= 5'999'999.f ? 5'999'999u : unsigned(time);
}

unsigned estimateMs(unsigned timer, unsigned laps, float completion) {
    if (!(completion > 0)) return 5'999'999;
    const float scale = float(laps + 1) / completion;
    const float time = float(timer) * scale;
    return time >= 5'999'982.f ? 5'999'999u : unsigned(time) + 17;
}

Standings standings(const std::array<Racer, fieldSize>& field, unsigned timer, unsigned laps,
                    const std::array<unsigned, fieldSize>& previous) {
    Standings result{};
    for (unsigned i = 0; i < fieldSize; ++i) {
        auto& s = result[i];
        s.racer = i;
        s.estimated = !field[i].finishMs;
        s.timeMs = s.estimated ? estimateMs(timer, laps, field[i].completion) : field[i].finishMs;
    }
    std::stable_sort(result.begin(), result.end(),
                     [](const Standing& a, const Standing& b) { return a.timeMs < b.timeMs; });
    for (unsigned place = 0; place < fieldSize; ++place) {
        auto& s = result[place];
        s.points = placePoints[place];
        s.previous = previous[s.racer];
        s.total = s.previous + s.points;
    }
    return result;
}

std::array<unsigned, fieldSize> ranking(const Standings& result) {
    std::array<unsigned, fieldSize> order{};
    std::iota(order.begin(), order.end(), 0u);
    std::stable_sort(order.begin(), order.end(), [&](unsigned a, unsigned b) {
        const auto &x = result[a], &y = result[b];
        if (x.total != y.total) return x.total > y.total;
        if ((x.racer == 0) != (y.racer == 0)) return x.racer == 0;
        return x.points > y.points;
    });
    for (auto& place : order) place = result[place].racer;
    return order;
}

void Cup::record(const rider::Grid& grid, const Standings& result) {
    finishGrid = grid;
    for (unsigned place = 0; place < fieldSize; ++place) {
        const auto& s = result[place];
        finishGrid[s.racer].gridSlot = place;
        totals[s.racer] = s.total;
    }
}

void Cup::recordBattle(const rider::Grid& grid, const Standings& result, int winner) {
    record(grid, result);
    if (winner >= 0 && ++roundWins.at(unsigned(winner)) >= schedule.wins) winnerSide = winner;
}

race::Selection Cup::next() const {
    auto following = current;
    ++following.round;
    if (schedule.battle) following.seed += following.round;
    if (!schedule.courses.empty() && (schedule.battle || following.round < schedule.courses.size())) {
        const auto& course = schedule.courses[following.round % schedule.courses.size()];
        following.cup = course.cup;
        following.race = course.race;
        following.variant = course.variant;
    } else if (!schedule.chooseCourse) {
        ++following.race;
    }
    following.previousGrid = finishGrid;
    following.previousPoints = totals;
    following.previousWins = roundWins;
    return following;
}

void Flow::finish(const rider::Grid& grid, const std::array<Racer, fieldSize>& field, unsigned timer, unsigned laps) {
    last = standings(field, timer, laps, cup.selection().previousPoints);
    cup.record(grid, last);
    cupOrder = ranking(last);
    finishAge = 0;
}

int Flow::opensResults() const { return cup.plan().battle ? battleResultsOpen : resultsOpen; }

void Flow::scoreBattle(const rider::Grid& grid, const std::array<int, fieldSize>& scores, int winner) {
    if (scored || !finished()) throw std::logic_error("Battle scores outside the round end");
    scored = true;
    const auto& previous = cup.selection().previousPoints;
    for (unsigned i = 0; i < fieldSize; ++i) {
        auto& s = last[i];
        s = {};
        s.racer = i;
        s.points = unsigned(std::max(0, scores[i]));
    }
    std::stable_sort(last.begin(), last.end(),
                     [](const Standing& a, const Standing& b) { return a.points > b.points; });
    for (auto& s : last) {
        s.previous = previous[s.racer];
        s.total = s.previous + s.points;
    }
    cup.recordBattle(grid, last, winner);
    cupOrder = ranking(last);
    // Without teams the totals list the series by round wins first, then by points.
    if (!cup.plan().teams) {
        const auto& wins = cup.wins();
        std::stable_sort(cupOrder.begin(), cupOrder.end(), [&](unsigned a, unsigned b) { return wins[a] > wins[b]; });
    }
}

void Flow::open(Page page, int focus) {
    const bool lastRace = cup.lastRace();
    const unsigned fade = current.fade;
    current = {};
    current.page = page;
    current.focus = focus;
    current.fade = fade;
    current.lastRace = lastRace;
    current.buttons = page == Page::pause || page == Page::confirm ? 2 : page == Page::choice ? (lastRace ? 2 : 3) : 0;
    for (int i = 0; i < int(current.buttons); ++i)
        if (i == focus) current.states[i].hover.state = Hover::State::selected;
    buttons = {};
    busy = false;
    leaveIn = switchIn = sinceMove = -1;
}

void Flow::schedule(Page page, int focus, int ticks) {
    nextPage = page;
    nextFocus = focus;
    switchIn = ticks;
}

void Flow::advance() {
    auto& f = current;
    ++f.age;
    for (int i = 0; i < int(f.buttons); ++i) {
        auto& b = f.states[i];
        b.hover.advance(i == f.focus, 6.f, 100.f, 92.f);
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

Action Flow::choose(port::license::Edges edges, bool plus) {
    auto& f = current;
    const int age = f.age;
    const bool results = f.page == Page::results || f.page == Page::totals || f.page == Page::teams;
    if (results) {
        const bool first = f.page == Page::results;
        if (age >= (first ? resultsTimeout : totalsTimeout) || (edges.confirm && age >= (first ? resultsInput : totalsInput))) {
            busy = true;
            f.leave = 0;
            // The team totals page shows like the totals page.
            const bool teams = f.page == Page::totals && cup.plan().teams;
            schedule(first ? Page::totals : teams ? Page::teams : Page::choice, 0, pageSwitch - 1);
        }
        return Action::none;
    }
    const int ready = f.page == Page::confirm ? confirmInput : f.page == Page::pause ? pauseInput : choiceInput;
    if (age < ready) return Action::none;
    auto resume = [&](int close) {
        paused = false;
        busy = true;
        f.backward = true;
        leaveIn = resumeLeave - 1;
        schedule(Page::none, 0, close - 1);
        return Action::resume;
    };
    // Over the race a direction against an end lets Confirm or Plus act on the same tick.
    const bool overRace = f.page == Page::pause || f.page == Page::confirm;
    if (edges.move.y) {
        const int next = std::clamp(f.focus - edges.move.y, 0, int(f.buttons) - 1);
        if (next != f.focus) {
            f.focus = next;
            f.states[next].selectIn = 0;
            sinceMove = 0;
            return Action::move;
        }
        if (!overRace) return Action::none;
    }
    if (overRace && sinceMove >= 0 && sinceMove <= moveBlock) return Action::none;
    if (f.page == Page::pause && plus) return resume(resumeClose);
    if (!edges.confirm) return Action::none;
    auto& button = f.states[f.focus];
    if (f.page == Page::choice && f.focus == 1) return Action::none;  // No replays are recorded.
    button.selectIn = button.ok = 0;
    if (f.page == Page::pause && f.focus == 0) return resume(resumeClose);
    if (f.page == Page::confirm && f.focus == 1) {
        if (!finished()) return resume(noClose);
        busy = true;
        f.backward = true;
        leaveIn = resumeLeave - 1;
        schedule(Page::choice, 2, confirmToChoice - 1);
        return Action::accept;
    }
    busy = true;
    leaveIn = acceptLeave - 1;
    const bool next = f.page == Page::choice && f.focus == 0;
    if (f.page == Page::confirm || next) {
        // Yes, or Next after the last race, returns to the main menu. The award
        // ceremony that follows the last race in the original is not available.
        fadeAge = 0;
        if (next && !cup.lastRace()) {
            if (cup.plan().chooseCourse) {
                menuIn = menuReturn;
                chooseNext = true;
                return Action::accept;
            }
            raceIn = retro ? nextRaceRetro : nextRacePal;
            return Action::accept;
        }
        menuIn = menuReturn;
        return Action::quit;
    }
    // Quit opens the confirmation dialog with No selected.
    schedule(Page::confirm, 1, (f.page == Page::pause ? pauseToConfirm : choiceToConfirm) - 1);
    return Action::accept;
}

Action Flow::step(Input input, RaceState race) {
    const bool plus = input.plus && !plusHeld;
    plusHeld = input.plus;
    if (raceIn == 0) raceIn = -1;
    if (raceIn > 0 && --raceIn == 0) {
        // The new race starts this tick and shows its own fade from black.
        cup.advance();
        fadeAge = finishAge = -1;
        scored = false;
        current = {};
        plusHeld = true;
        paused = busy = false;
        return record(Action::none);
    }
    if (menuIn > 0) --menuIn;
    if (fadeAge >= 0) ++fadeAge;
    auto action = Action::none;
    if (current.page == Page::none) {
        const bool pausable = retro ? race.phase >= race::Phase::grid && race.gridTick >= retroGridPause
                                    : race.phase == race::Phase::racing;
        if (finished()) {
            // Time Trials leave their finish to trial_results::Flow.
            if (!trial && finishAge == opensResults()) {
                if (cup.plan().battle && !scored) throw std::logic_error("Battle results before the final scores");
                open(Page::results, 0);
            }
        } else if (!trial && plus && pausable && race.phase != race::Phase::finish && menuIn < 0) {
            // Time Trials pause through trial_results::Flow.
            open(Page::pause, 0);
            paused = true;
            action = Action::pause;
        }
    } else {
        advance();
        const auto edges = buttons.poll(input);
        if (current.page != Page::none && !busy) action = choose(edges, plus);
    }
    current.fade = fadeAge < 0 ? 0 : unsigned(255 * std::clamp(fadeAge - fadeStart + 1, 0, fadeTicks) / fadeTicks);
    // The race HUD leaves partway into the pause page's entry and returns as it leaves.
    const bool overlay = (current.page == Page::pause || current.page == Page::confirm) &&
                         (current.page == Page::confirm || current.age >= hudHide) &&
                         !(current.backward && current.leave >= hudShow);
    current.hud = !overlay && !(finished() && !trial && finishAge >= opensResults());
    if (finishAge >= 0) ++finishAge;
    return record(action);
}

Action Flow::record(Action action) {
    written = (written + 1) % 3;
    delayed[written] = current;
    return action;
}

}  // namespace native::grand_prix
