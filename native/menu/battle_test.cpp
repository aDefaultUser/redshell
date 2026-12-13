// check_battle_flow: the Battle select, rules, stage group and stage pages, the round plan and selection, and
// round results, wins and next rounds in the race flow, without rendering or files.
#include <cstdio>
#include <stdexcept>

#include "grand_prix.hpp"
#include "logic/trial_logic.hpp"
#include "series.hpp"

namespace {
using namespace native;
using port::license::Input;

int failures = 0;

void check(bool ok, const char* what, int line) {
    if (ok) return;
    std::printf("FAIL line %d: %s\n", line, what);
    ++failures;
}
#define CHECK(x) check((x), #x, __LINE__)

Input key(char c) {
    Input input;
    input.confirm = c == 'A';
    input.back = c == 'B';
    input.up = c == 'u';
    input.down = c == 'd';
    input.left = c == 'l';
    input.right = c == 'r';
    return input;
}

// Steps a page until it takes input, then presses each key on its own tick with a release between.
template <class Flow>
port::series::Action press(Flow& flow, const char* keys) {
    port::series::Action last{};
    while (flow.age < port::series::inputAge) flow.step(Input{});
    for (const char* k = keys; *k; ++k) {
        last = flow.step(key(*k));
        flow.step(Input{});
    }
    return last;
}

template <class Flow>
void settle(Flow& flow) {
    for (int i = 0; i < 60 && !flow.finished(); ++i) flow.step(Input{});
}

// The select page: Balloon Battle first, Coin Runners second, Up or Right from the first to Rules
// (battle pal-up and pal-right), and a confirm that leaves after the measured 45 ticks.
void testSelectPage() {
    using port::series::Button;
    port::series::SelectFlow select;
    select.enter(false);
    CHECK(press(select, "u") == port::series::Action::focus && select.focus == int(Button::rules));
    select.enter(false);
    press(select, "r");
    CHECK(select.focus == int(Button::rules));
    press(select, "u");  // Rules is the top: nothing above it
    CHECK(select.focus == int(Button::rules));
    press(select, "l");
    CHECK(select.focus == int(Button::first));
    press(select, "d");
    CHECK(select.focus == int(Button::second));
    press(select, "d");
    CHECK(select.focus == int(Button::second));
    press(select, "u");
    CHECK(select.focus == int(Button::first));
    press(select, "dA");
    CHECK(select.chosen == Button::second && !select.finished());
    int ticks = 1;  // the release after the confirm
    while (!select.finished()) select.step(Input{}), ++ticks;
    CHECK(ticks == port::series::selectLeave && !select.backward);
    select.enter(true, Button::rules);
    CHECK(select.focus == int(Button::rules));
    press(select, "B");
    settle(select);
    CHECK(select.finished() && select.backward);
}

// The battle rules rows, cursor and committed choice, from the captured battle *-change,
// *-rules and *-steps schedules (one press per row change).
void testRulesPage() {
    using port::battle::Row;
    using port::series::Action;
    CHECK(port::battle::defaults(false).teams && !port::battle::defaults(true).teams);
    port::battle::RulesFlow rules(false);
    CHECK(rules.rules.wins == 2 && rules.rules.cpu == 1 && rules.rules.items == 0 &&
          rules.rules.order == port::series::Order::choose && rules.rules.vehicles == port::engine::Vehicles::both);
    // *-change: every radio row selected explicitly, the count changed, then OK.
    rules.enter();
    CHECK(press(rules, "l") == Action::focus && rules.cursor == 0 && rules.rules.cpu == 1);
    CHECK(press(rules, "A") == Action::select && rules.rules.cpu == 0 && rules.focus == int(Row::vehicles));
    press(rules, "rArArA");
    CHECK(rules.rules.vehicles == port::engine::Vehicles::karts && rules.rules.order == port::series::Order::random &&
          rules.rules.items == 1 && rules.focus == int(Row::wins));
    CHECK(press(rules, "r") == Action::change && rules.rules.wins == 3);
    CHECK(press(rules, "A") == Action::next && rules.focus == int(Row::ok));
    CHECK(press(rules, "l") == Action::none);
    CHECK(press(rules, "A") == Action::accept);
    int ticks = 1;
    while (!rules.finished()) rules.step(Input{}), ++ticks;
    CHECK(ticks == port::series::rulesLeave && !rules.backward);
    // *-rules: cursor moves and Down alone keep every choice; only the count changes.
    port::battle::RulesFlow kept(true);
    kept.enter();
    press(kept, "ldrdrdrdrdr");
    CHECK(kept.rules == (port::battle::Rules{.wins = 3}) && kept.focus == int(Row::ok));
    // Back on a later visit keeps the choices, and the page reopens on the top row.
    kept.enter();
    CHECK(kept.focus == 0 && kept.cursor == 1);
    press(kept, "u");  // Up from the top row does not wrap
    CHECK(kept.focus == 0);
    press(kept, "B");
    settle(kept);
    CHECK(kept.finished() && kept.backward && kept.rules.wins == 3);
    // *-steps: four Downs reach the count, which wraps through 2, 3, 4, 5, 8, 10.
    port::battle::RulesFlow steps(false);
    steps.enter();
    press(steps, "dddd");
    CHECK(steps.focus == int(Row::wins));
    const unsigned want[] = {10, 8, 5, 4, 3, 2, 10, 8, 5, 4, 3, 2, 10, 8};
    for (unsigned expected : want) {
        press(steps, "l");
        CHECK(steps.rules.wins == expected);
    }
    CHECK(port::series::detail::step(port::battle::winCounts, 10, 1) == 2);
}

// Stage groups and the group's stages: PAL's first stage, Retro Rewind's stage 28 on the
// supplied pack (and the first stage on a pack too small for it), and the start dialog the
// stage confirm opens on the same tick.
void testStagePage() {
    CHECK(port::battle::firstStage(false, 10) == 0 && port::battle::firstStage(true, 40) == 28 &&
          port::battle::firstStage(true, 28) == 0);
    CHECK(series::stageGroups(false, 10) == 2 && series::stageGroups(true, 40) == 10 && series::stageGroups(true, 30) == 8);
    CHECK(series::groupStages(false, 10, 1) == 5 && series::groupStages(true, 30, 7) == 2 &&
          series::groupStages(true, 0, 0) == 1);
    port::battle::GroupFlow groups;
    groups.groups = 10;
    groups.group = 7;
    groups.enter(false);
    CHECK(groups.focus == 7);
    press(groups, "rrr");
    CHECK(groups.focus == 0);
    press(groups, "u");  // Up steps back like Left
    CHECK(groups.focus == 9);
    CHECK(press(groups, "A") == port::series::Action::accept && groups.group == 9);

    port::trial::Flow stage(true, 9);
    stage.versus = true;
    stage.courses = 4;
    stage.handoff = int(port::cup::introTime);
    while (stage.age < port::trial::courseInput) stage.step(Input{});
    stage.step(key('d'));
    stage.step(Input{});
    CHECK(stage.focus == 1 && stage.rows() == 4);
    CHECK(stage.step(key('A')) == port::trial::Action::open && stage.dialogAge == 0 && stage.race == 1 &&
          stage.page == port::trial::Page::courses);
    port::trial::Action action{};
    int ticks = 0;
    for (; ticks < 100 && action != port::trial::Action::accept; ++ticks) action = stage.step(ticks % 2 ? Input{} : key('A'));
    CHECK(action == port::trial::Action::accept);
    ticks = 0;
    while (!stage.finished()) stage.step(Input{}), ++ticks;
    CHECK(ticks == int(port::cup::introTime) && stage.section() == port::cup::raceSection);
    // PAL groups hold five stages.
    port::trial::Flow five(false, 1);
    five.versus = true;
    five.courses = 5;
    while (five.age < port::trial::courseInput) five.step(Input{});
    five.step(key('u'));
    CHECK(five.focus == 4);
}

void testPlan() {
    port::battle::Rules rules = port::battle::defaults(true);
    const series::Entry entry{3, 1, 19, 1, false};
    auto first = series::firstBattle(rules, port::battle::Game::coin, true, entry, 9);
    CHECK(first.battle == race::Battle::coin && first.cup == 2 && first.race == 1 &&
          race::battleArena(first, true) == 9);
    CHECK(first.engineClass == 0 && first.cpuMode == 1u && !first.teams && first.driver == 3 &&
          first.vehicle == 19 && first.transmission == 1);
    auto pal = series::firstBattle(port::battle::defaults(false), port::battle::Game::balloon, false, entry, 7);
    CHECK(pal.cup == 1 && pal.race == 2 && pal.teams && pal.transmission == 0);
    auto plan = series::battlePlan(rules, true, 9, 40);
    CHECK(plan.battle && plan.chooseCourse && plan.courses.empty() && plan.wins == 2 && !plan.teams);
    rules.order = port::series::Order::inOrder;
    plan = series::battlePlan(rules, true, 38, 40);
    CHECK(!plan.chooseCourse && plan.courses.size() == 40 && plan.courses[0] == (grand_prix::Course{9, 2, 0}) &&
          plan.courses[1] == (grand_prix::Course{9, 3, 0}) && plan.courses[2] == (grand_prix::Course{0, 0, 0}));
    rules.order = port::series::Order::random;
    plan = series::battlePlan(rules, false, 4, 10);
    CHECK(plan.courses.size() == 10 && plan.courses[0] == (grand_prix::Course{0, 4, 0}));
}

grand_prix::RaceState racing(race::Phase phase) { return {phase, 5000}; }

// Ends a round at its time limit and scores it `late` ticks later, as Coin Runners does, then
// steps to the first results page. Returns the tick the results opened, -1 when they did not.
int playRound(grand_prix::Flow& flow, const std::array<int, 12>& scores, int winner, int late = 0) {
    flow.endBattle();
    for (int t = 0; t < 400; ++t) {
        if (t == late) flow.scoreBattle({}, scores, winner);
        flow.step(Input{}, racing(race::Phase::finish));
        if (flow.logical().page == grand_prix::Page::results) return t;
    }
    return -1;
}

template <class F>
bool throws(F f) {
    try {
        f();
    } catch (const std::logic_error&) {
        return true;
    }
    return false;
}

void testRounds() {
    port::battle::Rules rules = port::battle::defaults(false);
    rules.order = port::series::Order::inOrder;
    const auto first = series::firstBattle(rules, port::battle::Game::balloon, false, {}, 9);
    grand_prix::Flow flow(first, false, series::battlePlan(rules, false, 9, 10));
    std::array<int, 12> scores{};
    scores[3] = 4, scores[0] = 2, scores[5] = 2, scores[7] = -1;
    CHECK(throws([&] { flow.scoreBattle({}, scores, 1); }));  // not before the limit
    CHECK(playRound(flow, scores, 1) == 201);
    const auto& result = flow.result();
    CHECK(result[0].racer == 3 && result[0].points == 4 && result[1].racer == 0 && result[2].racer == 5);
    CHECK(result[11].points == 0 && result[3].racer == 1);  // a negative score shows as zero
    CHECK(!flow.cupState().lastRace() && flow.cupState().wins()[1] == 1);
    CHECK(throws([&] { flow.scoreBattle({}, scores, 1); }));  // exactly once
    // The next round takes the next stage of the list with its own seed and the totals so far.
    const auto next = flow.cupState().next();
    CHECK(next.round == 1 && next.cup == 0 && next.race == 0 && next.seed != first.seed && next.previousPoints[3] == 4);
    CHECK(next.previousWins[1] == 1 && next.previousWins[0] == 0);
    // A round already won once is decided by a second win.
    auto second = next;
    grand_prix::Flow decided(second, false, series::battlePlan(rules, false, 9, 10));
    playRound(decided, scores, 1);
    CHECK(decided.cupState().lastRace() && decided.cupState().champion() == 1);
    // A stage list repeats past its end.
    grand_prix::Cup cup(first, series::battlePlan(rules, false, 9, 10));
    for (int i = 0; i < 12; ++i) cup.advance();
    CHECK(cup.selection().round == 12 && race::battleArena(cup.selection(), false) == (9 + 12) % 10);
}

// The limit stops the clock and controls at once. Coin Runners keeps scoring (Retro Rewind 46
// updates longer): the standings, totals and wins come from that final state, the results
// still open 201 ticks after the limit, and pause stays closed in between.
void testLateScore() {
    auto rules = port::battle::defaults(true);
    const auto first = series::firstBattle(rules, port::battle::Game::coin, true, {}, 3);
    grand_prix::Flow flow(first, true, series::battlePlan(rules, true, 3, 40));
    flow.endBattle();
    CHECK(!flow.driving() && flow.finished() && !flow.battleScored());
    Input plus;
    plus.plus = true;
    for (int t = 0; t < 46; ++t) {
        flow.step(t == 10 ? plus : Input{}, racing(race::Phase::finish));
        CHECK(flow.logical().page == grand_prix::Page::none && !flow.holding());
    }
    // At the limit racer 1 led alone; two late coins give racer 4 the round.
    std::array<int, 12> scores{};
    scores[1] = 5, scores[4] = 6;
    flow.scoreBattle({}, scores, 4);
    CHECK(flow.result()[0].racer == 4 && flow.result()[0].points == 6 && flow.result()[1].racer == 1);
    CHECK(flow.cupState().wins()[4] == 1 && flow.cupState().wins()[1] == 0 && flow.order()[0] == 4);
    int opened = -1;
    for (int t = 46; t < 400 && opened < 0; ++t) {
        flow.step(Input{}, racing(race::Phase::finish));
        if (flow.logical().page == grand_prix::Page::results) opened = t;
    }
    CHECK(opened == 201);
    // Results cannot open on scores that are not final.
    grand_prix::Flow early(first, true, series::battlePlan(rules, true, 3, 40));
    CHECK(throws([&] { playRound(early, scores, 4, 300); }));
}

// A tie wins nothing; the battle ends when a side reaches the wins, whatever the points say.
void testWins() {
    auto rules = port::battle::defaults(false);  // PAL: teams
    rules.order = port::series::Order::inOrder;
    auto selection = series::firstBattle(rules, port::battle::Game::balloon, false, {}, 0);
    const auto plan = series::battlePlan(rules, false, 0, 10);
    CHECK(plan.teams && plan.wins == 2);
    struct Round {
        std::array<int, 12> scores;
        int winner;
    };
    // Red (even entrants) wins 3 to 1, Blue ties, Blue wins 20 to 0, Red wins 2 to 1.
    const std::array<Round, 4> rounds{{{{3, 1}, 0}, {{1, 1}, -1}, {{0, 20}, 1}, {{2, 1}, 0}}};
    for (unsigned r = 0; r < rounds.size(); ++r) {
        grand_prix::Flow flow(selection, false, plan);
        CHECK(playRound(flow, rounds[r].scores, rounds[r].winner, int(r)) == 201);
        const auto& cup = flow.cupState();
        const bool last = r + 1 == rounds.size();
        CHECK(cup.lastRace() == last && cup.champion() == (last ? 0 : -1));
        if (r == 1) CHECK(cup.wins()[0] == 1 && cup.wins()[1] == 0);  // the tie
        if (last) {
            CHECK(cup.wins()[0] == 2 && cup.wins()[1] == 1);
            // Blue has more points, Red the wins: Red is listed first and alone in first place.
            series::Points totals{};
            for (const auto& s : flow.result()) totals[s.racer] = s.total;
            const auto teams = series::teamStandings(totals, {cup.wins()[0], cup.wins()[1]});
            CHECK(series::teamTotals(totals)[1] > series::teamTotals(totals)[0]);
            CHECK(teams[0].team == 0 && teams[0].wins == 2 && teams[0].place == 0 && teams[1].place == 1);
            // VS standings keep their points order.
            CHECK(series::teamStandings(totals)[0].team == 1);
        }
        selection = cup.next();
    }
    // Individuals: the totals list round wins first.
    auto solo = port::battle::defaults(true);
    auto entrant = series::firstBattle(solo, port::battle::Game::coin, true, {}, 0);
    const auto soloPlan = series::battlePlan(solo, true, 0, 40);
    std::array<int, 12> a{}, b{};
    a[5] = 4, b[0] = 30, b[5] = 0;
    grand_prix::Flow one(entrant, true, soloPlan);
    playRound(one, a, 5);
    grand_prix::Flow two(one.cupState().next(), true, soloPlan);
    playRound(two, b, 0);
    CHECK(two.order()[0] == 0 && two.order()[1] == 5 && !two.cupState().lastRace());
    std::array<int, 12> c{};
    c[5] = 1;
    grand_prix::Flow three(two.cupState().next(), true, soloPlan);
    playRound(three, c, 5);
    // Racer 5 takes the battle with 5 points against the player's 30.
    CHECK(three.cupState().champion() == 5 && three.order()[0] == 5 && three.cupState().lastRace());
}

// The Items row offers three settings, none without items (battle pal-right and retro-right,
// f1130). The choice reaches the selection and every later round.
void testItems() {
    port::battle::RulesFlow rules(true);
    CHECK(rules.rules.items == 0 && rules.options(int(port::battle::Row::items)) == 3);
    rules.enter();
    press(rules, "ddd");
    CHECK(rules.focus == int(port::battle::Row::items));
    press(rules, "rrr");  // the cursor stops at the last option
    CHECK(rules.cursor == 2 && rules.rules.items == 0);
    press(rules, "A");
    CHECK(rules.rules.items == 2 && rules.focus == int(port::battle::Row::wins));
    for (const auto game : {port::battle::Game::balloon, port::battle::Game::coin}) {
        const auto choice = series::firstBattle(rules.rules, game, true, {}, 0);
        CHECK(choice.battle == (game == port::battle::Game::coin ? race::Battle::coin : race::Battle::balloon) &&
              choice.itemSetting == 2);
        grand_prix::Cup cup(choice, series::battlePlan(rules.rules, true, 0, 40));
        CHECK(cup.next().itemSetting == 2);
    }
}

}  // namespace

int main() {
    testSelectPage();
    testRulesPage();
    testStagePage();
    testPlan();
    testRounds();
    testLateScore();
    testWins();
    testItems();
    std::printf(failures ? "check_battle_flow: %d failures\n" : "check_battle_flow: all passed\n", failures);
    return failures ? 1 : 0;
}
