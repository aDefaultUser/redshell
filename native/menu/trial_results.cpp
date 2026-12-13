#include "trial_results.hpp"

#include <algorithm>

namespace native::trial_results {
namespace {

using grand_prix::Action;

// Logical ticks from the finish tick, as the Grand Prix results.
constexpr int resultsOpen = 202;
// Earliest accepted confirms. The trial pages were only observed accepting later
// presses, so these are the Grand Prix results, totals and choice ages.
constexpr int resultsInput = 141, recordsInput = 63, choiceInput = 15;
// A confirm, or a timeout, reaches the next page after these ticks. PAL moves on by
// itself and Retro Rewind holds the results page.
struct Edition {
    int toRecords, toChoice;
    int resultsTimeout, recordsTimeout;  // Page ages, or -1
};
constexpr Edition pal{16, 37, 615, 636}, retroRewind{12, 62, -1, -1};
// A choice fades to black from press + 32 over 20 ticks, and its controls leave from
// + 34. The press requests the section at once. The new section starts 58 ticks later
// (53 for the replay), the menu takes over a tick after its page activates at section
// + 67, and a race scene starts at section + 71 so that GO follows at section + 480.
constexpr int acceptLeave = 34, fadeStart = 32, fadeTicks = 20;
constexpr int retryHandoff = 58 + 71, replayHandoff = 53 + 71, pageHandoff = 58 + 68, menuHandoff = 58;
// A finished watch requests its section again 142 ticks later and fades out before it.
constexpr int loopHandoff = 142 + 71, loopFade = 142 - 58;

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

void Flow::finish() { finishAge = 0; }

void Flow::finishWatch() {
    finishAge = 0;
    // Called before this tick's step, which counts the tick.
    leave(Exit::loop, loopHandoff + 1, loopFade + 1);
}

void Flow::open(Page page) {
    const unsigned fade = current.fade;
    current = {};
    current.page = page;
    current.fade = fade;
    if (page == Page::choice) current.states[0].hover.state = grand_prix::Hover::State::selected;
    buttons = {};
    busy = false;
}

void Flow::leave(Exit exit, int handoff, int fadeFrom) {
    busy = true;
    chosen = exit;
    handoffIn = handoff;
    fadeAge = -fadeFrom;
}

Action Flow::choose(port::license::Edges edges) {
    auto& f = current;
    const auto& edition = retro ? retroRewind : pal;
    if (f.page != Page::choice) {
        const bool results = f.page == Page::results;
        const int timeout = results ? edition.resultsTimeout : edition.recordsTimeout;
        if ((timeout >= 0 && f.age >= timeout) || (edges.confirm && f.age >= (results ? resultsInput : recordsInput))) {
            busy = true;
            f.leave = 0;
            nextPage = results ? Page::records : Page::choice;
            switchIn = (results ? edition.toRecords : edition.toChoice) - 1;
        }
        return Action::none;
    }
    if (f.age < choiceInput) return Action::none;
    if (edges.move.y) {
        f.focus = (f.focus - edges.move.y + rowCount) % rowCount;
        f.states[f.focus].selectIn = 0;
        return Action::move;
    }
    // Back leaves the choice in place, and the online row is not offered offline.
    if (!edges.confirm || Row(f.focus) == Row::ranking) return Action::none;
    auto& button = f.states[f.focus];
    button.selectIn = button.ok = 0;
    leaveIn = acceptLeave - 1;
    switch (Row(f.focus)) {
        case Row::retry: leave(Exit::retry, retryHandoff, 0); break;
        case Row::course: leave(Exit::courses, pageHandoff, 0); break;
        case Row::character: leave(Exit::characters, pageHandoff, 0); break;
        case Row::replay: leave(Exit::replay, replayHandoff, 0); break;
        case Row::ranking: break;
        case Row::quit: leave(Exit::menu, menuHandoff, 0); return Action::quit;
    }
    return Action::accept;
}

Action Flow::step(Input input) {
    if (handoffIn > 0) --handoffIn;
    if (chosen != Exit::none) ++fadeAge;
    auto action = Action::none;
    if (current.page != Page::none) {
        auto& f = current;
        ++f.age;
        for (int i = 0; i < rowCount; ++i) {
            auto& b = f.states[i];
            if (f.page == Page::choice) b.hover.advance(i == f.focus, 6.f, 100.f, 92.f);
            b.loop = (b.loop + 1) % 199;
            if (b.selectIn >= 0) ++b.selectIn;
            if (b.ok >= 0) ++b.ok;
        }
        if (f.leave >= 0) ++f.leave;
        if (leaveIn >= 0 && leaveIn-- == 0) f.leave = 0;
        if (switchIn >= 0 && switchIn-- == 0) open(nextPage);
        const auto edges = buttons.poll(input);
        if (!busy) action = choose(edges);
    } else if (finished() && chosen == Exit::none && finishAge == resultsOpen) {
        open(Page::results);
    }
    const int black = chosen == Exit::none ? 0 : std::clamp(fadeAge - fadeStart + 1, 0, fadeTicks);
    current.fade = unsigned(255 * black / fadeTicks);
    // The race HUD leaves when the results open.
    current.hud = current.page == Page::none;
    if (finishAge >= 0) ++finishAge;
    return record(action);
}

Action Flow::record(Action action) {
    written = (written + 1) % 3;
    delayed[written] = current;
    return action;
}

}  // namespace native::trial_results
