// VS and Battle menus, rules, scoring, course order and the menu to race to menu route, without rendering.
// Routes replay the captured press schedules of the supplied reference runs.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <set>
#include <string>
#include <string_view>

#include "grand_prix.hpp"
#include "input.hpp"
#include "scene.hpp"
#include "series.hpp"

namespace {
using namespace native;
using port::license::Input;
using port::series::Order;
using port::series::Row;
using port::series::Rules;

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

void testTeams() {
    series::Points points{};
    std::copy(grand_prix::placePoints.begin(), grand_prix::placePoints.end(), points.begin());
    const auto totals = series::teamTotals(points);
    CHECK(totals[0] == 15 + 10 + 7 + 5 + 3 + 1 && totals[1] == 12 + 8 + 6 + 4 + 2 + 0);
    auto order = series::teamStandings(points);
    CHECK(order[0].team == 0 && order[0].place == 0 && order[1].team == 1 && order[1].place == 1);
    std::swap(points[0], points[11]);
    order = series::teamStandings(points);
    CHECK(order[0].team == 1 && order[0].total == 47 && order[1].total == 26 && order[1].place == 1);
    points.fill(4);
    order = series::teamStandings(points);
    CHECK(order[0].team == 0 && order[0].place == 0 && order[1].place == 0);  // A draw shares first place.
    unsigned members = 0;
    for (unsigned racer = 0; racer < series::fieldSize; ++racer) members += series::team(racer) == 0;
    CHECK(members == series::fieldSize / 2 && series::team(0) == 0);
}

void testCourses() {
    const auto pal = series::catalog(false), retro = series::catalog(true);
    CHECK(pal.size() == 16 && retro.size() == std::size_t(port::cup::retroCount) * 4);
    CHECK(pal[4].cup == 1 && pal[8].cup == 4 && pal[15].cup == 5 && pal[15].race == 3);
    Rules rules;
    rules.races = 4;
    CHECK(series::courses(rules, pal[3], pal).size() == 1);  // Choose fixes only the first.
    rules.order = Order::inOrder;
    auto list = series::courses(rules, pal[14], pal);
    CHECK(list.size() == 4 && list[0] == pal[14] && list[1] == pal[15] && list[2] == pal[0] && list[3] == pal[1]);
    rules.order = Order::random;
    rules.races = 16;
    list = series::courses(rules, pal[5], pal);
    CHECK(list == series::courses(rules, pal[5], pal) && list.size() == 16 && list[0] == pal[5]);
    std::set<std::pair<unsigned, unsigned>> seen;
    for (const auto& c : list) seen.insert({c.cup, c.race});
    CHECK(seen.size() == 16);  // One full pass without repeats.
    CHECK(list != series::courses(rules, pal[5], pal, 7));
    const auto plan = series::plan(rules, pal[5], pal);
    CHECK(plan.races == 16 && !plan.chooseCourse && !plan.teams && plan.courses == list);
    rules.order = Order::choose;
    rules.teams = true;
    const auto chosen = series::plan(rules, retro[9], retro);
    CHECK(chosen.chooseCourse && chosen.teams && chosen.courses.size() == 1);
}

// VS rules from the captured versus *-change, *-rules, *-count and *-steps schedules, one press
// per captured press.
template <class Flow>
port::series::Action press(Flow& flow, std::string_view keys) {
    port::series::Action last{};
    while (flow.age < port::series::inputAge) flow.step(Input{});
    for (char k : keys) {
        last = flow.step(key(k));
        flow.step(Input{});
    }
    return last;
}

void testRules() {
    using port::series::Action;
    for (bool retro : {false, true}) {
        const auto rules = port::series::defaults(retro);
        CHECK(port::series::classOption(retro, rules.engineClass).cc == 150 && rules.races == 4 && rules.cpu == 1 &&
              rules.items == 0 && rules.order == Order::choose && rules.vehicles == port::engine::Vehicles::both);
    }
    CHECK(port::series::classOption(true, 0).cc == 500 && port::series::classOption(true, 1).cc == 200 &&
          port::series::classOption(true, 3).custom && port::series::classOption(false, 0).cc == 50);
    // *-change: each row selected explicitly, the count lowered, then OK.
    port::series::RulesFlow change(false);
    change.enter();
    CHECK(press(change, "l") == Action::focus && change.rules.engineClass == 2);
    CHECK(press(change, "A") == Action::select && change.rules.engineClass == 1 && change.focus == int(Row::cpu));
    press(change, "rArArArA");
    CHECK(change.rules.cpu == 2 && change.rules.vehicles == port::engine::Vehicles::karts &&
          change.rules.order == Order::random && change.rules.items == 1 && change.focus == int(Row::races));
    CHECK(press(change, "l") == Action::change && change.rules.races == 3);
    CHECK(press(change, "A") == Action::next && change.focus == int(Row::ok));
    CHECK(press(change, "A") == Action::accept);
    // *-rules: cursor moves and Down alone keep every choice; only the count changes.
    port::series::RulesFlow kept(true);
    kept.enter();
    press(kept, "ldrdrdrdrdrd");
    CHECK(kept.rules == (Rules{.races = 5, .engineClass = 2}) && kept.focus == int(Row::ok));
    // The count survives a return, and the page reopens on the top row with its choice.
    kept.enter();
    CHECK(kept.focus == 0 && kept.cursor == 2 && kept.rules.races == 5);
    // *-count: Up from the top row does not wrap; Left there only moves the class cursor.
    press(kept, "uu");
    CHECK(kept.focus == 0);
    press(kept, "llllll");
    CHECK(kept.cursor == 0 && kept.rules.engineClass == 2);
    // *-steps: five Downs reach the count, which wraps through 2 to 32.
    port::series::RulesFlow steps(false);
    steps.enter();
    press(steps, "ddddd");
    CHECK(steps.focus == int(Row::races));
    const unsigned want[] = {3, 2, 32, 16, 12, 10, 8, 5, 4, 3, 2, 32, 16, 12};
    for (unsigned expected : want) {
        press(steps, "l");
        CHECK(steps.rules.races == expected);
    }
    // Items: four options including None.
    port::series::RulesFlow items(true);
    items.enter();
    press(items, "ddddrrrrA");
    CHECK(items.rules.items == 3 && items.options(int(Row::items)) == 4);

    const auto retro = series::firstRace(items.rules, true, {3, 0, 4, 1, true}, {7, 2, 1});
    CHECK(retro.cup == 7 && retro.race == 2 && retro.variant == 1 && retro.round == 0 && retro.transmission == 1 &&
          retro.seriesRaces == 4 && retro.itemSetting == 3);
    Rules custom;
    custom.engineClass = 3;  // Retro Rewind Custom keeps the 100cc pathway
    custom.cpu = 2;
    custom.vehicles = port::engine::Vehicles::bikes;
    const auto choice = series::firstRace(custom, true, {}, {});
    CHECK(choice.mirror && choice.engineClass == 2 && choice.cpuMode == 2u &&
          choice.cpuVehicles == rider::Vehicles::bikes);
    Rules fifty;
    fifty.engineClass = 0;
    CHECK(series::firstRace(fifty, false, {}, {}).engineClass == 0 && !series::firstRace(fifty, false, {}, {}).mirror);
}

rider::Grid grid() {
    rider::Grid g{};
    for (unsigned i = 0; i < g.size(); ++i) g[i] = {i, 3 * i % 36, 0, 11 - i};
    return g;
}

// Finish times by registration order: the given racers in this order, then the rest.
std::array<grand_prix::Racer, 12> finish(std::initializer_list<unsigned> first) {
    std::array<grand_prix::Racer, 12> field{};
    unsigned time = 100'000;
    std::vector<bool> done(12);
    for (unsigned racer : first) field[racer].finishMs = time += 500, done[racer] = true;
    for (unsigned racer = 0; racer < 12; ++racer)
        if (!done[racer]) field[racer].finishMs = time += 500;
    return field;
}

// Finish a race, step its results pages with confirms and choose the focused button.
std::vector<grand_prix::Page> results(grand_prix::Flow& flow, const std::array<grand_prix::Racer, 12>& field,
                                      const std::function<bool()>& done) {
    flow.finish(flow.selection().previousGrid.value_or(grid()), field, 100'000, 3);
    std::vector<grand_prix::Page> pages;
    for (int tick = 0; tick < 4000; ++tick) {
        flow.step(tick % 8 == 0 ? key('A') : Input{}, {race::Phase::finish, 0});
        if (pages.empty() || pages.back() != flow.logical().page) pages.push_back(flow.logical().page);
        if (done()) break;
    }
    return pages;
}

void testRaces() {
    using grand_prix::Page;
    const auto pal = series::catalog(false);
    Rules rules;
    rules.races = 3;
    rules.teams = true;
    rules.order = Order::inOrder;
    auto first = series::firstRace(rules, false, {0, 0, 0, 0, true}, pal[2]);
    grand_prix::Flow flow(first, false, series::plan(rules, pal[2], pal));
    // Race 1: the player wins and CPU 1 is third. Race 2 reverses them, a tie on 25.
    auto pages = results(flow, finish({0, 2, 1}), [&] { return flow.startRace(); });
    CHECK((pages == std::vector{Page::none, Page::results, Page::totals, Page::teams, Page::choice, Page::none}));
    CHECK(flow.selection().round == 1 && flow.selection().cup == pal[3].cup && flow.selection().race == pal[3].race);
    CHECK(flow.selection().previousPoints[0] == 15 && flow.selection().previousPoints[1] == 10);
    CHECK(flow.selection().previousGrid && (*flow.selection().previousGrid)[0].gridSlot == 0 &&
          (*flow.selection().previousGrid)[1].gridSlot == 2);
    results(flow, finish({1, 2, 0}), [&] { return flow.startRace(); });
    const auto& points = flow.selection().previousPoints;
    CHECK(points[0] == 25 && points[1] == 25 && points[2] == 24);
    const auto order = grand_prix::ranking(flow.result());
    CHECK(order[0] == 0 && order[1] == 1 && order[2] == 2);  // The tie keeps the player first.
    const auto teams = series::teamTotals(points);
    CHECK(teams[0] + teams[1] == 2 * (15 + 12 + 10 + 8 + 7 + 6 + 5 + 4 + 3 + 2 + 1));
    // The last race ends the series. Next returns to the menu.
    CHECK(flow.selection().round == 2 && flow.cupState().lastRace());
    pages = results(flow, finish({4}), [&] { return flow.toMenu(); });
    CHECK(pages.back() == Page::choice && flow.logical().lastRace && flow.toMenu() && !flow.toCourses());

    // Choose returns to the course choice after every race but the last, and solo has no team page.
    rules.teams = false;
    rules.order = Order::choose;
    rules.races = 2;
    first = series::firstRace(rules, false, {0, 0, 0, 0, true}, pal[0]);
    grand_prix::Flow chosen(first, false, series::plan(rules, pal[0], pal));
    pages = results(chosen, finish({}), [&] { return chosen.toCourses(); });
    CHECK((pages == std::vector{Page::none, Page::results, Page::totals, Page::choice}));
    CHECK(chosen.toCourses() && !chosen.toMenu() && chosen.cupState().next().round == 1);

    // The Grand Prix keeps four races of its cup.
    grand_prix::Flow cup(first, false);
    CHECK(!cup.cupState().lastRace() && cup.cupState().next().race == 1 && cup.cupState().next().cup == pal[0].cup);
}

// 32 races: the plan, the course lists and the last race.
void testLongSeries() {
    const auto pal = series::catalog(false);
    Rules rules;
    rules.races = 32;
    rules.order = Order::inOrder;
    const auto plan = series::plan(rules, pal[15], pal);
    CHECK(plan.races == 32 && plan.courses.size() == 32 && plan.courses[1] == pal[0] && plan.courses[31] == pal[14]);
    rules.order = Order::random;
    const auto random = series::courses(rules, pal[0], pal);
    std::set<std::pair<unsigned, unsigned>> first;
    for (unsigned i = 0; i < 16; ++i) first.insert({random[i].cup, random[i].race});
    CHECK(random.size() == 32 && first.size() == 16);
    rules.order = Order::choose;
    grand_prix::Cup cup(series::firstRace(rules, false, {}, pal[0]), series::plan(rules, pal[0], pal));
    for (int i = 0; i < 30; ++i) cup.advance();
    CHECK(cup.selection().round == 30 && !cup.lastRace());
    cup.advance();
    CHECK(cup.selection().round == 31 && cup.lastRace() && cup.selection().seriesRaces == 32);
}

// The rules' Items option reaches a later round's item tables (race::itemSetup): a VS series
// draws tables 2 and 3 in the option's mode, None without boxes, and battles keep their own
// tables in its mode. The Brake Drift setting rides along with the rest of the selection.
void testItemSetups() {
    const auto pal = series::catalog(false);
    for (unsigned items = 0; items < port::series::itemSettings; ++items) {
        Rules rules;
        rules.items = items;
        rules.order = Order::inOrder;
        auto first = series::firstRace(rules, true, {}, pal[0]);
        first.brakeDrift = true;
        grand_prix::Cup cup(first, series::plan(rules, pal[0], pal));
        cup.advance();
        const auto setup = race::itemSetup(cup.selection());
        CHECK(cup.selection().round == 1 && cup.selection().brakeDrift && setup.humanTable == 2 &&
              setup.cpuTable == 3 && setup.mode == (items < 3 ? items : 0) && setup.boxes == (items != 3));
    }
    for (unsigned items = 0; items < port::battle::itemSettings; ++items) {
        auto rules = port::battle::defaults(true);
        rules.items = items;
        rules.order = port::battle::Order::inOrder;
        for (const auto game : {port::battle::Game::balloon, port::battle::Game::coin}) {
            grand_prix::Cup cup(series::firstBattle(rules, game, true, {}, 3), series::battlePlan(rules, true, 3, 40));
            cup.advance();
            const auto setup = race::itemSetup(cup.selection());
            const bool coin = game == port::battle::Game::coin;
            CHECK(cup.selection().round == 1 && setup.humanTable == (coin ? 8u : 6u) &&
                  setup.cpuTable == (coin ? 9u : 7u) && setup.mode == items && setup.boxes);
        }
    }
}

using menu::Screen;

// Drives the menus from the title. After open(), play() applies a captured press schedule at the
// reference route ticks: the modes page shows at display tick 728 on the routes
// (check-pad assembly-menus), so ticks before it are skipped and later ticks keep their spacing.
struct Menus {
    static constexpr int modesShown = 728;
    menu::MenuFlow flow;
    menu::Display shown{};
    int step{}, anchor{};
    explicit Menus(bool retro) : flow(retro, true) {
        // Synthetic catalog: the first course has two versions on Retro Rewind, as on the supplied pack.
        flow.setTrialCatalog({[retro](unsigned cup, unsigned race) {
                                  return (cup == 1 && race == 0) || (retro && cup == 0 && race == 0) ? 2u : 1u;
                              },
                              {}});
        flow.setBattleStages(retro ? 40 : 10);
        shown = flow.step({}, true);
    }
    void tick(Input input = {}) {
        shown = flow.step(input, false);
        ++step;
    }
    void idle(int count) {
        for (int i = 0; i < count; ++i) tick();
    }
    void press(char c) {
        tick(key(c));
        idle(19);
    }
    bool reach(Screen page, char c = 'A', int tries = 30) {
        for (int i = 0; i < tries && shown.page != page; ++i) press(c);
        idle(30);
        return shown.page == page;
    }
    int now() const { return step - anchor + modesShown; }
    void open() {
        idle(60);
        CHECK(reach(Screen::menu));
        idle(40);
        tick(key('A'));
        for (int i = 0; i < 600 && shown.page != Screen::modes; ++i) tick();
        anchor = step;
        CHECK(shown.page == Screen::modes);
    }
    // Page changes as "tick:screen" from now to the given tick.
    std::string play(std::string_view schedule, int until) {
        menu::Script script;
        for (std::size_t start = 0; start < schedule.size();) {
            const auto end = std::min(schedule.find(' ', start), schedule.size());
            const auto press = schedule.substr(start, end - start);
            if (menu::number(press.substr(0, press.find_first_of("-:"))) > unsigned(modesShown)) script.add(press);
            start = end + 1;
        }
        std::string changes;
        while (now() < until) {
            const auto before = shown.page;
            tick(script.apply(unsigned(now() + 1)));
            if (shown.page != before) changes += (changes.empty() ? "" : " ") + std::to_string(now()) + ":" +
                                                 std::to_string(int(shown.page));
        }
        return changes;
    }
};

// Captured schedules (verify-gp-next drive-5 versus and battle inputs), the part after the modes page.
constexpr std::string_view versusFirst =
    "760-763:down 776-779:down 820-824:A 965-968:A 1100-1103:A 1250-1253:A 1400-1403:A 1550-1553:A "
    "1700-1703:A 1850-1853:A 2000-2003:A";
constexpr std::string_view versusSecond =
    "760-763:down 776-779:down 820-824:A 920-922:down 965-968:A 1100-1103:A 1250-1253:A 1400-1403:A "
    "1550-1553:A 1700-1703:A 1850-1853:A 2000-2003:A 2150-2153:A 2300-2303:A 2450-2453:A";
constexpr std::string_view versusRight = "760-763:down 776-779:down 820-824:A 920-923:right 965-968:A";
constexpr std::string_view versusUp = "760-763:down 776-779:down 820-824:A 920-923:up 965-968:A";
constexpr std::string_view versusChange =
    "760-763:down 776-779:down 820-824:A 920-923:right 965-968:A 1110-1113:left 1150-1153:A 1190-1193:right "
    "1230-1233:A 1270-1273:right 1310-1313:A 1350-1353:right 1390-1393:A 1430-1433:right 1470-1473:A "
    "1510-1513:left 1550-1553:A 1590-1593:A 1690-1693:left 1730-1733:A";
constexpr std::string_view versusRulesRoute =
    "760-763:down 776-779:down 820-824:A 920-923:right 965-968:A 1110-1113:left 1150-1153:down 1190-1193:right "
    "1230-1233:down 1270-1273:right 1310-1313:down 1350-1353:right 1390-1393:down 1430-1433:right "
    "1470-1473:down 1510-1513:right 1550-1553:down 1590-1593:A 1700-1703:A 1810-1813:A";
constexpr std::string_view battleFirst =
    "760-763:down 776-779:down 792-795:down 820-824:A 965-968:A 1100-1103:A 1250-1253:A 1400-1403:A "
    "1550-1553:A 1700-1703:A 1850-1853:A 2000-2003:A 2150-2153:A 2300-2303:A 2450-2453:A";
constexpr std::string_view battleSecond =
    "760-763:down 776-779:down 792-795:down 820-824:A 920-922:down 965-968:A 1100-1103:A 1250-1253:A "
    "1400-1403:A 1550-1553:A 1700-1703:A 1850-1853:A 2000-2003:A 2150-2153:A 2300-2303:A 2450-2453:A";
constexpr std::string_view battleChange =
    "760-763:down 776-779:down 792-795:down 820-824:A 920-923:right 965-968:A 1110-1113:left 1150-1153:A "
    "1190-1193:right 1230-1233:A 1270-1273:right 1310-1313:A 1350-1353:right 1390-1393:A 1430-1433:right "
    "1470-1473:A 1510-1513:left 1550-1553:A 1590-1593:A 1690-1693:left 1730-1733:A";

// Screens as the routes number them.
constexpr int drivers = int(Screen::drivers), vehicles = int(Screen::vehicles), transmission = int(Screen::transmission),
              drift = int(Screen::drift), cups = int(Screen::cups), course = int(Screen::seriesCourse),
              versusSelect = int(Screen::versusSelect), versusRules = int(Screen::seriesRules),
              battleSelect = int(Screen::battleGame), battleRules = int(Screen::battleRules),
              teams = int(Screen::teams), groups = int(Screen::battleGroup), stage = int(Screen::battleStage),
              end = int(Screen::end);

std::string expect(std::initializer_list<std::pair<int, int>> changes) {
    std::string text;
    for (auto [tick, page] : changes) text += (text.empty() ? "" : " ") + std::to_string(tick) + ":" + std::to_string(page);
    return text;
}

void route(bool retro, std::string_view name, std::string_view schedule, int until, const std::string& want,
           Menus* keep = nullptr) {
    Menus local(retro);
    Menus& m = keep ? *keep : local;
    m.open();
    const auto got = m.play(schedule, until);
    std::printf("%s %.*s: %s\n", retro ? "retro" : "pal", int(name.size()), name.data(), got.c_str());
    if (got != want) {
        std::printf("FAIL %s %.*s expected %s\n", retro ? "retro" : "pal", int(name.size()), name.data(), want.c_str());
        ++failures;
    }
}

// The measured routes: every page at its reference activation plus the display's two ticks.
void testRoutes(bool retro) {
    route(retro, "versus-right", versusRight, 1200, expect({{870, versusSelect}, {1012, versusRules}}));
    route(retro, "versus-up", versusUp, 1200, expect({{870, versusSelect}, {1012, versusRules}}));
    route(retro, "versus-change", versusChange, 1800,
          expect({{870, versusSelect}, {1012, versusRules}, {1645, versusSelect}, {1777, drivers}}));
    route(retro, "versus-rules", versusRulesRoute, 1900,
          expect({{870, versusSelect}, {1012, versusRules}, {1645, versusSelect}, {1747, versusRules}}));
    route(retro, "battle-change", battleChange, 1800,
          expect({{870, battleSelect}, {1012, battleRules}, {1605, battleSelect}, {1777, drivers}}));
    {
        Menus m(retro);
        if (!retro) {
            route(retro, "versus-first", versusFirst, 2100,
                  expect({{870, versusSelect}, {1012, drivers}, {1201, vehicles}, {1301, drift}, {1449, cups},
                          {1552, course}, {1956, end}}),
                  &m);
            const auto selection = m.flow.raceSelection();
            CHECK(selection && !selection->teams && selection->cup == 0 && selection->race == 0 &&
                  selection->engineClass == 2 && selection->itemSetting == 0 && m.flow.racePlan().races == 4);
        }
    }
    {
        Menus m(retro);
        const auto want = retro ? expect({{870, versusSelect}, {1012, drivers}, {1205, vehicles}, {1304, transmission},
                                          {1449, drift}, {1599, cups}, {1702, course}, {2256, end}})
                                : expect({{870, versusSelect}, {1012, drivers}, {1201, teams}, {1304, vehicles},
                                          {1451, drift}, {1599, cups}, {1702, course}, {2106, end}});
        route(retro, "versus-second", versusSecond, 2500, want, &m);
        const auto selection = m.flow.raceSelection();
        CHECK(selection && selection->teams && selection->cup == 0 && selection->race == 0 &&
              selection->variant == 0 && m.flow.racePlan().teams);
    }
    for (bool coin : {false, true}) {
        Menus m(retro);
        const auto want = retro ? expect({{870, battleSelect}, {1012, drivers}, {1205, teams}, {1304, vehicles},
                                          {1454, transmission}, {1599, drift}, {1749, groups}, {1852, stage},
                                          {2256, end}})
                                : expect({{870, battleSelect}, {1012, drivers}, {1201, teams}, {1304, vehicles},
                                          {1451, drift}, {1599, groups}, {1702, stage}, {2106, end}});
        route(retro, coin ? "battle-second" : "battle-first", coin ? battleSecond : battleFirst, 2500, want, &m);
        const auto selection = m.flow.raceSelection();
        CHECK(selection.has_value());
        if (!selection) continue;
        CHECK(selection->battle == (coin ? race::Battle::coin : race::Battle::balloon));
        CHECK(race::battleArena(*selection, retro) == (retro ? 28u : 0u) && selection->engineClass == 0);
        // PAL battles in teams; Retro Rewind's Team Battle setting starts disabled.
        CHECK(selection->teams == !retro && m.flow.racePlan().battle && m.flow.racePlan().wins == 2);
    }
}

// Back: rules, select, driver, Check Teams and vehicles each return one page, keeping the focus
// and the rules.
void testBack(bool retro) {
    Menus m(retro);
    m.open();
    m.play(versusChange.substr(0, versusChange.find(" 1590")), 1560);
    CHECK(m.shown.page == Screen::seriesRules);
    m.press('B');
    CHECK(m.reach(Screen::versusSelect, '-', 4) && m.shown.select->focus == int(port::series::Button::rules));
    m.press('l');
    m.press('d');
    m.press('A');
    CHECK(m.reach(Screen::drivers, '-', 10));
    m.press('B');
    CHECK(m.reach(Screen::versusSelect, '-', 10) && m.shown.select->focus == int(port::series::Button::second));
    m.press('B');
    CHECK(m.reach(Screen::modes, '-', 10));
    // The rules chosen before survive the way back and in again.
    m.press('A');
    CHECK(m.reach(Screen::versusSelect, '-', 10));
    m.press('r');
    m.press('A');
    CHECK(m.reach(Screen::seriesRules, '-', 10) && m.shown.seriesRules->rules.races == 3 &&
          m.shown.seriesRules->rules.items == 1);
    m.press('B');
    CHECK(m.reach(Screen::versusSelect, '-', 10));
    m.press('l');
    m.press('d');
    m.press('A');
    CHECK(m.reach(Screen::drivers, '-', 10));
    m.press('A');
    const auto next = retro ? Screen::vehicles : Screen::teams;  // Team VS: Check Teams on PAL only
    CHECK(m.reach(next, '-', 20));
    m.press('B');
    CHECK(m.reach(Screen::drivers, '-', 20));
    if (retro) return;
    m.press('A');
    CHECK(m.reach(Screen::teams, '-', 20));
    m.press('A');
    CHECK(m.reach(Screen::vehicles, '-', 20));
    m.press('B');
    CHECK(m.reach(Screen::teams, '-', 20));
}

// Later races: the cups or stage groups open again with the setup, points, items and grid kept.
void testLater(bool retro) {
    {
        Menus m(retro);
        m.open();
        m.play(versusChange, 1800);
        CHECK(m.shown.page == Screen::drivers);
        for (int i = 0; i < 60 && !m.flow.raceSelection(); ++i) m.press('A');
        const auto selection = m.flow.raceSelection();
        CHECK(selection.has_value());
        if (!selection) return;
        CHECK(selection->round == 0 && selection->cpuMode == 2u && selection->cpuVehicles == rider::Vehicles::karts &&
              selection->itemSetting == 1 && selection->engineClass == 1);  // 100cc on PAL, 200cc on Retro Rewind
        const auto plan = m.flow.racePlan();
        CHECK(plan.races == 3 && !plan.chooseCourse && plan.courses.size() == 3);  // Random
        // Random needs no menu between races; the race flow takes the next course from the plan.
        grand_prix::Flow race(*selection, retro, plan);
        results(race, finish({3}), [&] { return race.startRace(); });
        CHECK(race.selection().round == 1 && race.selection().itemSetting == 1 &&
              race.selection().previousPoints[3] == 15);
    }
    {
        Menus m(retro);
        m.open();
        m.play(versusSecond, 2500);
        const auto selection = m.flow.raceSelection();
        CHECK(selection.has_value());
        if (!selection) return;
        grand_prix::Flow race(*selection, retro, m.flow.racePlan());
        results(race, finish({3, 0}), [&] { return race.toCourses(); });
        CHECK(race.toCourses());
        m.flow.continueSeries(race.cupState().next());
        m.idle(40);
        CHECK(m.shown.page == Screen::cups && m.shown.seriesRound && m.shown.seriesPoints[3] == 15);
        m.press('r');
        m.press('A');
        CHECK(m.reach(Screen::seriesCourse, '-', 3));
        m.press('d');
        m.press('A');
        for (int i = 0; i < 20 && !m.flow.raceSelection(); ++i) m.press('A');
        const auto next = m.flow.raceSelection();
        CHECK(next && next->round == 1 && next->teams && next->previousPoints[3] == 15 && next->previousGrid &&
              next->driver == selection->driver && next->race == 1 &&
              next->cup == (retro ? 2u : 1u));  // Right: PAL's next cup, Retro Rewind's next column
        // Team totals over registration slots that alternate.
        // Finish order 3, 0, then the rest in slot order: red (even slots) 36, blue 37.
        if (next) CHECK((series::teamTotals(next->previousPoints) == std::array<unsigned, 2>{36, 37}));
        // Back on a later race's cups leaves the series for the main menu.
        grand_prix::Flow second(*next, retro, m.flow.racePlan());
        results(second, finish({}), [&] { return second.toCourses(); });
        m.flow.continueSeries(second.cupState().next());
        m.idle(30);
        m.press('B');
        CHECK(m.reach(Screen::menu, '-', 5) && !m.flow.raceSelection());
    }
    {
        Menus m(retro);
        m.open();
        m.play(battleFirst, 2500);
        const auto selection = m.flow.raceSelection();
        CHECK(selection.has_value());
        if (!selection) return;
        grand_prix::Cup cup(*selection, m.flow.racePlan());
        m.flow.continueSeries(cup.next());
        m.idle(40);
        CHECK(m.shown.page == Screen::battleGroup && m.shown.battleGroup->focus == (retro ? 7 : 0));
        m.press('r');
        m.press('A');
        CHECK(m.reach(Screen::battleStage, '-', 3) && m.shown.firstStage == (retro ? 32u : 5u));
        m.press('d');
        for (int i = 0; i < 20 && !m.flow.raceSelection(); ++i) m.press('A');
        const auto next = m.flow.raceSelection();
        CHECK(next && next->round == 1 && race::battleArena(*next, retro) == (retro ? 33u : 6u) &&
              next->battle == race::Battle::balloon);
    }
}

}  // namespace

int main() {
    testTeams();
    testCourses();
    testRules();
    testRaces();
    testLongSeries();
    testItemSetups();
    for (bool retro : {false, true}) {
        testRoutes(retro);
        testBack(retro);
        testLater(retro);
    }
    if (failures) return EXIT_FAILURE;
    std::puts("series checks passed");
    return EXIT_SUCCESS;
}
