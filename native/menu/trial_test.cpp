// Time Trials page timing and the finish pages, against the measured input ages.
#include <cstdio>
#include <cstdlib>

#include "grand_prix.hpp"
#include "trial_results.hpp"
#include "logic/trial_logic.hpp"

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

void testFinish() {
    using native::grand_prix::Action;
    native::race::Selection selection;
    selection.trial = native::race::Trial::solo;
    native::grand_prix::Flow flow(selection, false);
    const native::grand_prix::RaceState racing{native::race::Phase::finish, 6000};
    flow.finishTrial();
    // The Grand Prix flow leaves a trial finish to the results flow: no exit and no pause.
    for (int age = 0; age < 2000; ++age) {
        port::license::Input input = press(age % 2 == 0);
        input.plus = age % 3 == 0;
        CHECK(flow.step(input, racing) == Action::none);
    }
    CHECK(!flow.toMenu() && !flow.startRace() && flow.logical().page == native::grand_prix::Page::none);
}

// Ticks below count from the finish tick, so a press at "offset" N from the first
// sampled finished tick is tick N + 1.
namespace results {
using native::trial_results::Exit;
using native::trial_results::Flow;
using native::trial_results::Page;

struct Run {
    Flow flow;
    int tick = -1;
    explicit Run(bool retro) : flow(retro) { flow.finish(); }
    // Step through the given finish tick with a single-tick input there.
    native::grand_prix::Action at(int target, port::license::Input input = {}) {
        while (tick + 1 < target) {
            flow.step({});
            ++tick;
        }
        ++tick;
        return flow.step(input);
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

void testPages() {
    // PAL with confirms at offsets 450, 600 and 750: 0x2D at +202, 0x2E at +467 and 0x21 at +638.
    Run pal(false);
    CHECK(pal.until(Page::results) == 202 && pal.flow.logical().age == 0);
    CHECK(!pal.flow.logical().hud);
    pal.at(451, press(true));
    CHECK(pal.until(Page::records) == 467);
    pal.at(601, press(true));
    CHECK(pal.until(Page::choice) == 638 && pal.flow.logical().focus == 0);
    CHECK(pal.at(751, press(true)) == native::grand_prix::Action::accept && pal.flow.choice() == Exit::retry);
    // The retry section starts at +809 and its race scene two ticks after the race pages
    // at +876, which puts GO at +1289 as on the reference.
    int audio = -1;
    while (pal.flow.exit() == Exit::none && pal.tick < 2000) {
        pal.at(pal.tick + 1);
        if (pal.flow.raceAudio()) audio = pal.tick;
    }
    CHECK(pal.tick == 751 + 58 + 71 && pal.flow.exit() == Exit::retry && audio == pal.tick - 2);
    CHECK(pal.flow.logical().fade == 255);

    // Retro Rewind: +463 and +663 with the same presses.
    Run retro(true);
    retro.at(451, press(true));
    CHECK(retro.until(Page::records) == 463);
    retro.at(601, press(true));
    CHECK(retro.until(Page::choice) == 663);

    // Without input PAL moves on at +833 and +1506. Retro Rewind holds the results page.
    Run idle(false);
    CHECK(idle.until(Page::records) == 833 && idle.until(Page::choice) == 1506);
    Run hold(true);
    hold.at(15800 - 10883);
    CHECK(hold.flow.logical().page == Page::results);

    // The earliest accepted confirms on each page. Held confirms, like the throttle at the
    // finish, need a new press.
    Run early(false);
    early.at(342, press(true));
    early.at(345);
    CHECK(early.flow.logical().page == Page::results && early.flow.logical().leave < 0);
    early.at(343 + 5, press(true));
    CHECK(early.until(Page::records) == 348 + 16);
    early.at(364 + 62, press(true));
    early.at(364 + 70);
    CHECK(early.flow.logical().page == Page::records && early.flow.logical().leave < 0);
    early.at(364 + 63 + 10, press(true));
    CHECK(early.until(Page::choice) == 437 + 37);
    Run age15 = early;
    early.at(474 + 14, press(true));
    early.at(474 + 15);
    CHECK(early.flow.choice() == Exit::none);
    age15.at(474 + 15, press(true));
    CHECK(age15.flow.choice() == Exit::retry);

    Run held(false);
    port::license::Input throttle = press(true);
    for (int t = 0; t < 700; ++t) held.at(t, throttle);
    CHECK(held.flow.logical().page == Page::results && held.flow.logical().leave < 0);
}

void testChoices() {
    // The choose tests: directions at offsets 756, 792 and 828, confirm at 932. The
    // section request is the press. It changes 58 ticks later (53 for the replay), the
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
            Run run(retro);
            run.at(451, press(true));
            run.at(601, press(true));
            CHECK(run.until(Page::choice) > 0);
            const int moves[]{757, 793, 829};
            for (int i = 0; i < c.downs; ++i) run.at(moves[i], press(false, false, -1));
            for (int i = 0; i < c.ups; ++i) run.at(moves[i], press(false, false, 1));
            run.at(933, press(true));
            CHECK(run.flow.choice() == c.exit);
            CHECK(run.handoff() == 933 + c.handoff && run.flow.exit() == c.exit);
        }
        // Back leaves the choice page in place, and the online row does nothing offline.
        Run run(retro);
        run.at(451, press(true));
        run.at(601, press(true));
        run.until(Page::choice);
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
    }
}

void testWatch() {
    // A finished watch requests its section again 142 ticks later, with no pages,
    // and the next scene puts GO 622 ticks after the finish.
    Flow flow(false);
    flow.finishWatch();
    int tick = 0, pages = 0;
    for (; flow.exit() == Exit::none && tick < 1000; ++tick) {
        flow.step(press(tick % 2 == 0));
        pages += flow.logical().page != Page::none;
    }
    CHECK(tick - 1 == 142 + 71 && flow.exit() == Exit::loop && !pages);
    CHECK(flow.logical().fade == 255);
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
}  // namespace

int main() {
    testCourse();
    testVariant();
    testGhosts();
    testFinish();
    results::testPages();
    results::testChoices();
    results::testWatch();
    results::testRecords();
    if (failures) return EXIT_FAILURE;
    std::puts("trial checks passed");
    return EXIT_SUCCESS;
}
