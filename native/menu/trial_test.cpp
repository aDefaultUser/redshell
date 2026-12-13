// Time Trials page timing and the finish pages, against the measured input ages.
#include <cstdio>
#include <cstdlib>

#include "grand_prix.hpp"
#include "trial_results.hpp"
#include "logic/trial_logic.hpp"
#include "race_timing.hpp"

#include <string_view>

namespace {
using port::trial::Action;
using port::trial::Flow;
using port::trial::Page;

int failures = 0;

void check(bool ok, const char* what, int line) {
    if (ok) return;
    std::printf("FAIL line %d: %s\n", line, what);
    ++failures;
}
#define CHECK(x) check((x), #x, __LINE__)

port::license::Input press(bool confirm, bool back = false, int dy = 0) {
    port::license::Input input;
    input.confirm = confirm;
    input.back = back;
    input.up = dy > 0;
    input.down = dy < 0;
    return input;
}

// Step to the given page age with no input.
void idleTo(Flow& f, int age) {
    while (f.age < age) f.step({});
}

Flow coursePage(bool retro = false) {
    Flow f(retro, 0);
    f.ghosts = {1, 1, 1, 1};
    f.step({});  // Activation tick, age 0
    return f;
}

void testCourse() {
    auto f = coursePage();
    CHECK(f.page == Page::courses && f.age == 0);
    idleTo(f, 16);
    CHECK(f.step(press(true)) == Action::none);  // Age 17 confirm is too early
    f = coursePage();
    idleTo(f, 17);
    CHECK(f.step(press(true)) == Action::choose);  // Age 18
    for (int i = 1; i < port::trial::toGhosts; ++i) f.step({});
    CHECK(f.page == Page::courses);
    f.step({});
    CHECK(f.page == Page::ghosts && f.age == 0 && f.focus == 0);

    f = coursePage();
    idleTo(f, 15);
    CHECK(f.step(press(false, true)) == Action::none);  // Age 16 back is too early
    f.step({});
    f = coursePage();
    idleTo(f, 16);
    CHECK(f.step(press(false, true)) == Action::back);  // Age 17
    int ticks = 0;
    Action last = Action::none;
    while (last != Action::cups && ticks < 100) {
        last = f.step({});
        ++ticks;
    }
    CHECK(last == Action::cups && ticks == port::trial::courseReturn);

    // The course list wraps from the first row to the fourth.
    f = coursePage();
    idleTo(f, 17);
    CHECK(f.step(press(false, false, 1)) == Action::focus && f.focus == 3);
}

void testVariant() {
    auto f = coursePage(true);
    f.variants[0] = 2;
    f.ghosts[0] = 0b01;
    idleTo(f, 17);
    CHECK(f.step(press(true)) == Action::choose);
    for (int i = 0; i < port::trial::courseLeave; ++i) f.step({});
    CHECK(f.page == Page::variants && f.age == 0);
    idleTo(f, 20);
    CHECK(f.step(press(true)) == Action::none);  // Age 21
    f.step({});
    // Down and Up both reach the second version.
    auto down = f;
    CHECK(down.step(press(false, false, -1)) == Action::focus && down.focus == 1);
    f.step({});
    CHECK(f.step(press(false, false, 1)) == Action::focus && f.focus == 1);
    f.step({});
    CHECK(f.step(press(true)) == Action::choose && f.variant == 1);
    for (int i = 0; i < port::trial::toGhosts; ++i) f.step({});
    CHECK(f.page == Page::ghosts);
    // No recording for this version: only Solo is selectable.
    CHECK(!f.hasGhost() && f.focus == int(port::trial::Choice::solo));
    idleTo(f, 17);
    // Moving skips Ghost Race and Replay.
    f.step(press(false, false, 1));
    CHECK(f.focus != int(port::trial::Choice::challenge) && f.focus != int(port::trial::Choice::watch));
    f.step({});
    // Back from the ghost list returns straight to the course page.
    CHECK(f.step(press(false, true)) == Action::back);
    for (int i = 0; i < port::trial::ghostReturn; ++i) f.step({});
    CHECK(f.page == Page::courses && f.focus == 0);
}

Flow ghostPage(bool retro) {
    auto f = coursePage(retro);
    idleTo(f, 17);
    f.step(press(true));
    for (int i = 0; i < port::trial::toGhosts; ++i) f.step({});
    return f;
}

void testGhosts() {
    auto f = ghostPage(false);
    CHECK(f.page == Page::ghosts && f.rows() == 3);
    idleTo(f, 15);
    CHECK(f.step(press(false, false, 1)) == Action::none);  // Age 16 is too early
    f = ghostPage(false);
    idleTo(f, 16);
    CHECK(f.step(press(false, false, 1)) == Action::focus && f.focus == 2);  // Up wraps to Solo

    auto r = ghostPage(true);
    idleTo(r, 16);
    CHECK(r.step(press(false, false, 1)) == Action::focus && r.focus == 3);  // Select Ghost
    r.step({});
    CHECK(r.step(press(true)) == Action::none && r.dialogAge < 0);  // Offers nothing offline

    // The start dialog opens on the press and accepts from age 23.
    f = ghostPage(false);
    idleTo(f, 30);
    CHECK(f.step(press(true)) == Action::open && f.dialogAge == 0);
    for (int i = 1; i < 22; ++i) f.step({});
    auto exact = f;
    exact.step({});
    CHECK(exact.step(press(true)) == Action::accept);  // Age 23
    CHECK(f.step(press(true)) == Action::none);  // Age 22
    f.step({});
    auto back = f;
    CHECK(f.step(press(true)) == Action::accept);  // Age 24 after the release
    int ticks = 0;
    while (!f.finished() && ticks < 400) {
        f.step({});
        ++ticks;
    }
    CHECK(f.finished() && ticks == port::trial::raceHandoff && f.section() == port::trial::raceSection);
    CHECK(f.fadeAlpha() == 255);

    CHECK(back.step(press(false, true)) == Action::cancel);
    ticks = 0;
    while (back.dialogAge >= 0 && ticks < 100) {
        back.step({});
        ++ticks;
    }
    CHECK(back.dialogAge < 0 && back.page == Page::ghosts && !back.finished());

    // Watch Replay enters its own section.
    f = ghostPage(false);
    idleTo(f, 20);
    f.step(press(false, false, -1));
    f.step({});
    f.step(press(true));
    for (int i = 0; i < 30; ++i) f.step({});
    f.step(press(true));
    while (!f.finished()) f.step({});
    CHECK(f.choice == port::trial::Choice::watch && f.section() == port::trial::watchSection);
}

using GpAction = native::grand_prix::Action;
using native::grand_prix::RaceState;
using native::race::Phase;
constexpr RaceState finished{Phase::finish, 6000}, racing{Phase::racing, 1000};

void testFinish() {
    native::race::Selection selection;
    selection.trial = native::race::Trial::solo;
    native::grand_prix::Flow flow(selection, false);
    // The Grand Prix flow leaves a trial to the trial flow: no pause while racing...
    for (int t = 0; t < 40; ++t) {
        port::license::Input input;
        input.plus = t % 2 == 1;
        CHECK(flow.step(input, racing) == GpAction::none && !flow.holding());
    }
    flow.finishTrial();
    // ...and no pages, exit or pause after its finish.
    for (int age = 0; age < 2000; ++age) {
        port::license::Input input = press(age % 2 == 0);
        input.plus = age % 3 == 0;
        CHECK(flow.step(input, finished) == GpAction::none);
    }
    CHECK(!flow.toMenu() && !flow.startRace() && flow.logical().page == native::grand_prix::Page::none);
}

// Ticks below count from the first step, which is the finish tick for finished runs.
namespace results {
using native::trial_results::Exit;
using native::trial_results::Flow;
using native::trial_results::Mode;
using native::trial_results::Page;

struct Run {
    Flow flow;
    RaceState race;
    int tick = -1;
    explicit Run(bool retro, Mode mode = Mode::drive, RaceState state = finished) : flow(retro, mode), race(state) {
        if (state.phase == Phase::finish) flow.finish();
    }
    // Step through the given tick with a single-tick input there.
    GpAction at(int target, port::license::Input input = {}) {
        while (tick + 1 < target) {
            flow.step({}, race);
            ++tick;
        }
        ++tick;
        return flow.step(input, race);
    }
    // The first tick from now with the page, or -1.
    int until(Page page, int limit = 20000) {
        while (flow.logical().page != page && tick < limit) at(tick + 1);
        return flow.logical().page == page ? tick : -1;
    }
    int handoff(int limit = 20000) {
        while (flow.exit() == Exit::none && tick < limit) at(tick + 1);
        return flow.exit() == Exit::none ? -1 : tick;
    }
};

port::license::Input plusPress() {
    port::license::Input input;
    input.plus = true;
    return input;
}

void testPages() {
    // A quick PAL attempt, ticks from its finish at 7992: results 0x2D at +202,
    // presses at ages 16, 37 and 19 reach 0x2E at +234, 0x21 at +308 and request Retry at +327.
    Run pal(false);
    CHECK(pal.until(Page::results) == 202 && pal.flow.logical().age == 0 && !pal.flow.logical().hud);
    pal.at(218, press(true));
    CHECK(pal.until(Page::records) == 234);
    pal.at(271, press(true));
    CHECK(pal.until(Page::choice) == 308 && pal.flow.logical().focus == 0);
    CHECK(pal.at(327, press(true)) == GpAction::accept && pal.flow.choice() == Exit::retry);
    // The retry section starts at +58 and its race scene two ticks after the race page
    // at +125, which puts GO 538 after the press.
    int audio = -1;
    while (pal.flow.exit() == Exit::none && pal.tick < 2000) {
        pal.at(pal.tick + 1);
        if (pal.flow.raceAudio()) audio = pal.tick;
    }
    CHECK(pal.tick == 327 + 58 + 71 && pal.flow.exit() == Exit::retry && audio == pal.tick - 2);
    CHECK(pal.flow.logical().fade == 255);

    // retro-realmin from 10883: ages 12, 62 and 19 give 0x2E at +226, 0x21 at +350 and Retry at +369.
    Run retro(true);
    retro.at(214, press(true));
    CHECK(retro.until(Page::records) == 226);
    retro.at(288, press(true));
    CHECK(retro.until(Page::choice) == 350);
    CHECK(retro.at(369, press(true)) == GpAction::accept && retro.flow.choice() == Exit::retry);

    // One tick earlier is ignored on every page (pal-f5/pres/prec, retro-f4/realpres/realprec),
    // and a later press still works.
    for (const bool r : {false, true}) {
        const int results = r ? 12 : 16, records = r ? 62 : 37;
        Run early(r);
        early.at(202 + results - 1, press(true));
        early.at(202 + results + 20);
        CHECK(early.flow.logical().page == Page::results && early.flow.logical().leave < 0);
        early.at(202 + results + 21, press(true));
        const int recordsAt = early.until(Page::records);
        CHECK(recordsAt == 202 + results + 21 + results);
        early.at(recordsAt + records - 1, press(true));
        early.at(recordsAt + records + 30);
        CHECK(early.flow.logical().page == Page::records && early.flow.logical().leave < 0);
        early.at(recordsAt + records + 31, press(true));
        const int choiceAt = early.until(Page::choice);
        CHECK(choiceAt == recordsAt + records + 31 + records);
        Run late = early;
        early.at(choiceAt + 18, press(true));
        early.at(choiceAt + 19);
        CHECK(early.flow.choice() == Exit::none);
        late.at(choiceAt + 19, press(true));
        CHECK(late.flow.choice() == Exit::retry);
    }

    // Without input PAL moves on at +833 and +1506. Retro Rewind holds the results page.
    Run idle(false);
    CHECK(idle.until(Page::records) == 833 && idle.until(Page::choice) == 1506);
    Run hold(true);
    hold.at(15800 - 10883);
    CHECK(hold.flow.logical().page == Page::results);

    // A confirm held from the race, like the throttle at the finish, needs a new press.
    Run held(false);
    for (int t = 0; t < 700; ++t) held.at(t, press(true));
    CHECK(held.flow.logical().page == Page::results && held.flow.logical().leave < 0);
}

// The choice page reached through the records, with presses at ages 16 and 37.
Run atChoice(bool retro) {
    Run run(retro);
    run.at(218, press(true));
    run.at(300, press(true));
    run.until(Page::choice);
    return run;
}

void testChoices() {
    // The section request is the press. It changes 58 ticks later (53 for the replay), the
    // menu takes over a tick after its page at section + 67, and a race two ticks after.
    struct Case {
        int downs, ups;
        Exit exit;
        int handoff;
    };
    const Case cases[]{{1, 0, Exit::courses, 58 + 68},
                       {2, 0, Exit::characters, 58 + 68},
                       {3, 0, Exit::replay, 53 + 71},
                       {0, 1, Exit::menu, 58}};
    for (const bool retro : {false, true}) {
        for (const auto& c : cases) {
            Run run = atChoice(retro);
            const int moves[]{757, 793, 829};
            for (int i = 0; i < c.downs; ++i) run.at(moves[i], press(false, false, -1));
            for (int i = 0; i < c.ups; ++i) run.at(moves[i], press(false, false, 1));
            run.at(933, press(true));
            CHECK(run.flow.choice() == c.exit);
            CHECK(run.handoff() == 933 + c.handoff && run.flow.exit() == c.exit);
        }
        // Back leaves the choice page in place, and the online row does nothing offline.
        Run run = atChoice(retro);
        run.at(757, press(false, true));
        for (int i = 0; i < 4; ++i) run.at(793 + 36 * i, press(false, false, -1));
        CHECK(run.flow.logical().focus == int(native::trial_results::Row::ranking));
        run.at(1000, press(true));
        run.at(1470);
        CHECK(run.flow.logical().page == Page::choice && run.flow.choice() == Exit::none);
        // Down from Quit wraps to Retry.
        run.at(1500, press(false, false, -1));
        run.at(1530, press(false, false, -1));
        CHECK(run.flow.logical().focus == int(native::trial_results::Row::retry));
        // A focus change blocks a confirm on its tick and the next.
        run.at(1560, press(false, false, -1));
        CHECK(run.at(1561, press(true)) == GpAction::none && run.flow.choice() == Exit::none);
        CHECK(run.at(1563, press(true)) == GpAction::accept && run.flow.choice() == Exit::courses);
    }
}

// A driven attempt paused with Plus at tick 10.
Run paused(bool retro) {
    Run run(retro, Mode::drive, racing);
    CHECK(run.at(10, plusPress()) == GpAction::pause && run.flow.holding());
    CHECK(run.flow.logical().page == Page::pause && run.flow.logical().age == 0);
    return run;
}

void testPause() {
    for (const bool retro : {false, true}) {
        // Continue first works at age 18, the menu closes 17 later and another pause
        // works from the tick after.
        Run run = paused(retro);
        CHECK(!run.flow.driving());
        Run early = run;
        early.at(27, press(true));
        early.at(60);
        CHECK(early.flow.holding() && early.flow.logical().page == Page::pause);
        CHECK(run.at(28, press(true)) == GpAction::resume && !run.flow.holding() && run.flow.driving());
        CHECK(run.until(Page::none) == 28 + 17);
        CHECK(run.at(28 + 17 + 1, plusPress()) == GpAction::pause);  // The tick after it closes
        Run closing = paused(retro);
        closing.at(28, press(true));
        CHECK(closing.at(28 + 17, plusPress()) == GpAction::none);  // Not on the closing tick
        // The HUD hides from age 8 and returns 6 ticks into the controls leaving.
        Run hud = paused(retro);
        hud.at(17);
        CHECK(hud.flow.logical().hud);
        hud.at(18);
        CHECK(!hud.flow.logical().hud);

        // Plus on any row resumes, Up from Continue wraps to Quit, and the four choices
        // request their sections with the race still held.
        Run plus = paused(retro);
        plus.at(40, press(false, false, -1));
        CHECK(plus.at(45, plusPress()) == GpAction::resume);
        struct Case {
            int dy, moves;
            Exit exit;
            int handoff;
        };
        const Case cases[]{{-1, 1, Exit::restart, 53 + 71},
                           {-1, 2, Exit::courses, 58 + 68},
                           {-1, 3, Exit::characters, 58 + 68},
                           {1, 1, Exit::menu, 58}};
        for (const auto& c : cases) {
            Run choose = paused(retro);
            for (int i = 0; i < c.moves; ++i) choose.at(36 + 20 * i, press(false, false, c.dy));
            CHECK(choose.flow.logical().focus == (c.dy > 0 ? 4 : c.moves));
            const auto action = choose.at(100, press(true));
            CHECK(action == (c.exit == Exit::menu ? GpAction::quit : GpAction::accept) && choose.flow.choice() == c.exit);
            CHECK(choose.until(Page::none) == 148 && choose.flow.holding() && !choose.flow.logical().hud);
            CHECK(choose.handoff() == 100 + c.handoff && choose.flow.holding());
            CHECK(choose.flow.raceAudio() == false);
        }
        // Back does nothing.
        Run back = paused(retro);
        back.at(40, press(false, true));
        back.at(80);
        CHECK(back.flow.holding() && back.flow.logical().page == Page::pause);
    }
    // PAL pauses from GO, Retro Rewind 23 grid ticks after the grid starts. Not after the finish.
    Run grid(false, Mode::drive, {Phase::countdown, 300});
    CHECK(grid.at(5, plusPress()) == GpAction::none);
    Run retroGrid(true, Mode::drive, {Phase::grid, 22});
    CHECK(retroGrid.at(5, plusPress()) == GpAction::none);
    retroGrid.race.gridTick = 23;
    CHECK(retroGrid.at(7, plusPress()) == GpAction::pause);
    Run done(false);
    CHECK(done.at(5, plusPress()) == GpAction::none && !done.flow.holding());
}

void testFocusGate() {
    // A focus change blocks Confirm and Plus on its tick and the next. A
    // held direction repeats at 15 and blocks again. Pause at 10, action at 70.
    struct Case {
        int dy, gap;
        bool plus;
        Exit exit;  // none: still paused, or resumed with resume
        bool resume;
    };
    const Case cases[]{{-1, 0, false, Exit::none, false}, {-1, 1, true, Exit::none, false},
                       {-1, 2, false, Exit::restart, false}, {-1, 2, true, Exit::none, true},
                       {-1, 15, false, Exit::none, false}, {-1, 16, true, Exit::none, false},
                       {-1, 17, false, Exit::courses, false}, {-1, 17, true, Exit::none, true},
                       {1, 1, false, Exit::none, false}, {1, 2, false, Exit::menu, false},
                       {1, 17, false, Exit::characters, false}};
    for (const bool retro : {false, true})
        for (const auto& c : cases) {
            Run run = paused(retro);
            for (int t = 70 - c.gap; t <= 76; ++t) {
                auto input = press(false, false, c.dy);
                if (t == 70) (c.plus ? input.plus : input.confirm) = true;
                run.at(t, input);
            }
            run.at(140);
            CHECK(run.flow.choice() == c.exit && run.flow.holding() == (c.exit != Exit::none || !c.resume));
        }
    // Left and right move nothing and block nothing.
    Run side = paused(false);
    for (int t = 70; t <= 76; ++t) {
        auto input = press(false);
        input.left = true;
        input.plus = t == 70;
        side.at(t, input);
    }
    CHECK(!side.flow.holding());
}

// A staff ghost watch with its menu opened by Plus at tick 10.
Run watching(bool retro, Mode mode = Mode::watch) {
    Run run(retro, mode, racing);
    CHECK(run.at(10, plusPress()) == GpAction::pause && !run.flow.holding());
    return run;
}

void testWatch() {
    for (const bool retro : {false, true}) {
        // Four rows. Confirm at ages 16 and 17 is ignored, 18 continues and the menu
        // closes 17 later. The replay never holds and Plus does not close the menu.
        Run run = watching(retro);
        CHECK(run.flow.logical().page == Page::watch && !run.flow.driving());
        for (const int age : {16, 17}) {
            Run early = run;
            early.at(10 + age, press(true));
            early.at(80);
            CHECK(early.flow.logical().page == Page::watch && early.flow.logical().leave < 0);
        }
        run.at(29, plusPress());
        CHECK(run.flow.logical().page == Page::watch && run.flow.logical().leave < 0);
        CHECK(run.at(30, press(true)) == GpAction::resume);
        CHECK(run.until(Page::none) == 47 && !run.flow.holding());

        // Restart Replay: section +53, the race two ticks after its page at +120.
        Run restart = watching(retro);
        restart.at(45, press(false, false, -1));
        CHECK(restart.at(70, press(true)) == GpAction::accept && restart.flow.choice() == Exit::restart);
        CHECK(restart.until(Page::none) == 70 + 48 && restart.handoff() == 70 + 53 + 71);
        // Start Race: section +58, page +125, two racers with the player's setup.
        Run race = watching(retro);
        race.at(40, press(false, false, -1));
        race.at(60, press(false, false, -1));
        race.at(100, press(true));
        CHECK(race.flow.choice() == Exit::challenge && race.handoff() == 100 + 58 + 71);

        // End Replay opens the dialog at +48 with No selected. Confirm works from age 16.
        // No reopens the watch menu 16 later on End Replay. Yes returns to the courses.
        Run end = watching(retro);
        end.at(40, press(false, false, 1));
        CHECK(end.flow.logical().focus == 3);
        CHECK(end.at(100, press(true)) == GpAction::accept && end.flow.choice() == Exit::none);
        CHECK(end.until(Page::confirm) == 148 && end.flow.logical().focus == 1);
        Run no = end;
        end.at(148 + 15, press(true));
        end.at(148 + 40);
        CHECK(end.flow.logical().page == Page::confirm);
        no.at(148 + 16, press(true));
        CHECK(no.until(Page::watch) == 148 + 16 + 16 && no.flow.logical().focus == 3);
        Run yes = end;
        yes.at(200, press(false, false, -1));  // Down from No stays on No
        CHECK(yes.flow.logical().focus == 1);
        yes.at(220, press(false, false, 1));
        CHECK(yes.flow.logical().focus == 0);
        yes.at(250, press(true));
        CHECK(yes.flow.choice() == Exit::courses && yes.handoff() == 250 + 58 + 68);
    }
    // The menu opens from the update after GO. A Confirm or Plus already down then counts.
    Run go(false, Mode::watch, {Phase::racing, port::cup::RaceTiming::raceStart});
    CHECK(go.at(0, press(true)) == GpAction::none);
    go.race.gridTick += 1;
    CHECK(go.at(1, press(true)) == GpAction::pause && go.flow.logical().page == Page::watch);
    // A finished staff ghost requests its section again 142 ticks later, with no pages.
    Flow loop(false, Mode::watch);
    loop.finishWatch();
    int tick = 0, pages = 0;
    for (; loop.exit() == Exit::none && tick < 1000; ++tick) {
        loop.step(press(tick % 2 == 0), finished);
        pages += loop.logical().page != Page::none;
    }
    CHECK(tick - 1 == 142 + 71 && loop.exit() == Exit::restart && !pages && loop.logical().fade == 255);
}

void testReplay() {
    for (const bool retro : {false, true}) {
        // Three rows. Continue closes the menu 15 after the press.
        Run run = watching(retro, Mode::replay);
        CHECK(run.flow.logical().page == Page::replay);
        run.at(95, press(true));
        CHECK(run.until(Page::none) == 95 + 15);
        // Down wraps from Quit Replay to Continue Replay.
        Run wrap = watching(retro, Mode::replay);
        wrap.at(40, press(false, false, 1));
        CHECK(wrap.flow.logical().focus == 2);
        wrap.at(60, press(false, false, -1));
        CHECK(wrap.flow.logical().focus == 0);
        // Restart Replay: the menu closes after 46, section +53.
        Run restart = watching(retro, Mode::replay);
        restart.at(50, press(false, false, -1));
        restart.at(95, press(true));
        CHECK(restart.flow.choice() == Exit::restart && restart.until(Page::none) == 95 + 46);
        CHECK(restart.handoff() == 95 + 53 + 71);
        // Quit Replay opens the choice page after 46 with no section or fade, over the
        // moving replay. Retry from there is section +58.
        Run quit = watching(retro, Mode::replay);
        quit.at(50, press(false, false, 1));
        quit.at(95, press(true));
        CHECK(quit.until(Page::choice) == 95 + 46 && quit.flow.choice() == Exit::none);
        CHECK(quit.flow.logical().fade == 0 && !quit.flow.holding());
        quit.at(95 + 46 + 69, press(true));
        CHECK(quit.flow.choice() == Exit::retry && quit.handoff() == 95 + 46 + 69 + 58 + 71);
    }
    // A finished replay closes its menu 15 ticks later and changes section at +268.
    Run full = watching(false, Mode::replay);
    full.at(60);
    full.flow.finishWatch();
    full.race = finished;
    CHECK(full.until(Page::none) == 60 + 1 + 15);
    CHECK(full.handoff() == 60 + 1 + 268 + 71 && full.flow.exit() == Exit::restart);
    // After quitting to the choice page, the finish leaves that page to the player.
    Run stay = watching(false, Mode::replay);
    stay.at(50, press(false, false, 1));
    stay.at(95, press(true));
    stay.until(Page::choice);
    stay.flow.finishWatch();
    stay.race = finished;
    stay.at(stay.tick + 600);
    CHECK(stay.flow.logical().page == Page::choice && stay.flow.choice() == Exit::none);
}

void testRecords() {
    native::trial_results::Records records;
    const unsigned laps1[]{32216, 31020, 31052}, laps2[]{30000, 33000, 33000}, laps3[]{31000, 31000, 31000};
    CHECK(records.add(94288, laps1, 0, 1, 5) && records.bestLap->ms == 31020 && records.bestLap->attempt == 1);
    CHECK(!records.add(96000, laps2, 1, 2, 5) && records.bestLap->ms == 30000 && records.bestLap->attempt == 2);
    CHECK(!records.add(94288, laps3, 2, 3, 5));  // A tie is not a new record and stays below.
    CHECK(records.times.size() == 3 && records.times[0].attempt == 1 && records.times[1].attempt == 3);
    for (unsigned i = 0; i < 4; ++i) records.add(99000 + i, laps3, 0, 1, 5);
    CHECK(records.times.size() == 5 && records.times.back().ms == 99001 && records.attempts == 7);
    CHECK(records.add(90000, laps3, 0, 1, 5) && records.times.front().attempt == 8);
}
}  // namespace results

// Grand Prix pause, paused at 10 with the action at 70. A move blocks
// Confirm and Plus for two ticks, a direction against an end blocks nothing.
void testGrandPrixGate() {
    using native::grand_prix::Flow;
    using native::grand_prix::Page;
    native::race::Selection selection;
    struct Case {
        int downAt26, dy, gap;
        bool plus;
        const char* result;  // hold, resume or dialog
    };
    const Case cases[]{{0, -1, 0, false, "hold"},   {0, -1, 1, true, "hold"},     {0, -1, 2, false, "dialog"},
                       {0, -1, 15, true, "resume"}, {0, 1, 0, false, "resume"},   {0, 1, 1, true, "resume"},
                       {1, 1, 0, false, "hold"},    {1, 1, 1, true, "hold"},      {1, 1, 2, false, "resume"},
                       {1, -1, 0, false, "dialog"}, {1, -1, 0, true, "resume"},   {1, 1, 15, false, "resume"}};
    for (const bool retro : {false, true})
        for (const auto& c : cases) {
            Flow flow(selection, retro);
            for (int t = 0; t <= 140; ++t) {
                port::license::Input input;
                input.plus = t == 10;
                if (c.downAt26 && (t == 36 || t == 37)) input.down = true;
                if (t >= 70 - c.gap && t <= 76) (c.dy > 0 ? input.up : input.down) = true;
                if (t == 70) (c.plus ? input.plus : input.confirm) = true;
                flow.step(input, racing);
            }
            const char* result = flow.logical().page == Page::confirm ? "dialog" : flow.holding() ? "hold" : "resume";
            CHECK(std::string_view(result) == c.result);
        }
}
}  // namespace

int main() {
    testCourse();
    testVariant();
    testGhosts();
    testFinish();
    results::testPages();
    results::testChoices();
    results::testPause();
    results::testFocusGate();
    results::testWatch();
    results::testReplay();
    results::testRecords();
    testGrandPrixGate();
    if (failures) return EXIT_FAILURE;
    std::puts("trial checks passed");
    return EXIT_SUCCESS;
}
