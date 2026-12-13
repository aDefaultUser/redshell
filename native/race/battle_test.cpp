// check_battle [FILES [MOD]]: battle scoring, clock and hit rules, the arena's falls, eliminations,
// revives and coins on a synthetic floor with twelve real drivers, and with the disc files (and the
// Retro Rewind folder) the real rules files, every arena's resources and a short round.
#include <bit>
#include <cstdio>
#include <filesystem>
#include <initializer_list>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>

#include "battle.hpp"
#include "course_objects.hpp"
#include "race_frame.hpp"
#include "race_items.hpp"

using namespace native;
using namespace native::battle;

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        std::printf("FAIL %s\n", what.c_str());
    }
}

// minigame.kmg on the disc (attacker +1, victim -1 on the last balloon) and Retro Rewind's
// Rinigame.kmg (also -1 per pop and +1 for the last).
Rules discRules(Game game) {
    Rules rules{.game = game, .timeLimitMs = 180000, .score = {1, 0, -1, 0, 0, 0}};
    rules.coins = {71, 40, 11, 16, 50, 3, 3};
    rules.endDelay = game == Game::coin ? 1 : 0;
    return rules;
}

std::array<Team, entrants> individuals() {
    std::array<Team, entrants> teams{};
    teams.fill(Team::none);
    return teams;
}

std::array<Team, entrants> redBlue() {
    std::array<Team, entrants> teams{};
    for (unsigned i = 0; i < entrants; ++i) teams[i] = i % 2 ? Team::blue : Team::red;
    return teams;
}

void balloons() {
    const auto teams = individuals();
    Score score(discRules(Game::balloon), teams);
    check(score.at(4).balloons == 3 && score.at(4).score == 0, "three balloons at GO");
    auto change = score.pop(1, 4);
    check(change.popped && !change.eliminated && score.at(1).score == 1 && score.at(4).score == 0, "pop +1/0");
    score.pop(2, 4);
    change = score.pop(3, 4);
    check(change.eliminated && score.at(4).balloons == 0, "third pop eliminates");
    check(score.at(4).score == 0, "victim score stops at zero");
    check(!score.pop(1, 4).popped && score.at(1).score == 1, "no pop without balloons");
    score.pop(5, 6);
    score.pop(6, 1);
    score.pop(6, 1);
    change = score.pop(6, 1);
    check(change.eliminated && score.at(1).score == 0 && score.at(6).score == 3, "elimination costs the victim one");
    score.revive(4);
    check(score.at(4).balloons == 3, "revive gives three");
    // Steals: the thief must hold balloons, a full thief only pops the victim's.
    check(score.steal(7, 1).moved == 0 && score.at(7).balloons == 3, "eliminated thief steals nothing");
    score.steal(7, 8);
    score.steal(9, 8);
    check(score.at(8).balloons == 5 && score.at(8).score == 2, "steal moves one up to five");
    change = score.steal(10, 8);
    check(change.popped && !change.moved && score.at(8).balloons == 5 && score.at(10).balloons == 2,
          "a full thief pops the stolen balloon");
    // A loss without an attacker.
    Score loss(discRules(Game::balloon), teams);
    loss.pop(0, 2);
    loss.pop(0, 2);
    change = loss.lose(2);
    check(change.eliminated && loss.at(2).score == 0, "fall takes the last balloon");
    loss.pop(2, 3);
    check(loss.at(2).score == 1, "an eliminated attacker still scores the pop");
}

void teams() {
    const auto sides = redBlue();
    Score score(discRules(Game::balloon), sides);
    const auto change = score.pop(0, 2);
    check(change.popped && score.at(0).score == 0 && score.at(2).balloons == 2, "teammate pop scores team deltas");
    check(!score.steal(2, 0).popped, "no steal between teammates");
    score.pop(0, 1);
    score.pop(2, 3);
    score.pop(5, 4);
    auto result = score.result();
    check(result.teams && result.teamPoints[0] == 2 && result.teamPoints[1] == 1 && result.winner == 0, "red wins 2-1");
    score.pop(7, 6);
    result = score.result();
    check(result.winner == -1, "a team tie gives no winner");
}

void retroRules() {
    Rules rules = discRules(Game::balloon);
    rules.score = {1, 1, -1, -1, 1, -1};
    const auto teams = individuals();
    Score score(rules, teams);
    score.pop(0, 1);
    score.pop(2, 1);
    check(score.at(0).score == 1 && score.at(1).score == 0, "Rinigame pop costs the victim");
    score.pop(0, 3);
    score.pop(0, 3);
    score.pop(0, 3);
    check(score.at(0).score == 5, "Rinigame last pop bonus");
}

void coins() {
    const auto teams = individuals();
    Score score(discRules(Game::coin), teams);
    check(score.at(0).balloons == 0 && score.at(0).coins == 0, "coin runners start empty");
    check(score.pop(1, 0).dropped == 0, "nothing to drop");
    score.collect(0, 7);
    check(score.pop(1, 0).dropped == 4 && score.at(0).coins == 3 && score.at(0).score == 3, "hit drops half rounded up");
    score.collect(0, 1);
    check(score.pop(1, 0).dropped == 3 && score.at(0).coins == 1, "hit drops at least three");
    check(score.lose(0).dropped == 1 && score.at(0).coins == 0, "loss drops what is left");
    score.collect(0, 9);
    check(score.lose(0).dropped == 5 && score.at(0).coins == 4, "a fall drops half rounded up as a hit does");
    score.collect(0, 1);
    check(score.lose(0).dropped == 3 && score.at(0).coins == 2, "a fall drops at least three");
    score.collect(2, 10);
    const auto change = score.steal(2, 3);
    check(change.moved == 3 && score.at(3).coins == 3 && score.at(2).coins == 7, "steal moves three coins");
    score.rerank();
    check(score.at(2).rank == 1 && score.at(3).rank == 2, "coin ranks follow coins");
    const auto sides = redBlue();
    Score team(discRules(Game::coin), sides);
    team.collect(0, 5);
    check(team.steal(0, 2).moved == 0, "no coin steal between teammates");
}

void ranks() {
    const auto teams = individuals();
    Score score(discRules(Game::balloon), teams);
    score.rerank();
    for (unsigned i = 0; i < entrants; ++i) check(score.at(i).rank == i + 1, "initial ranks in entrant order");
    score.pop(7, 0);  // PAL race.tsv 3454: entrant 7 leads, the others shift down in order
    score.rerank();
    check(score.at(7).rank == 1 && score.at(0).rank == 2 && score.at(6).rank == 8 && score.at(8).rank == 9,
          "first pop ranking");
    score.pop(0, 5);  // a tie with 7 keeps 7 ahead
    score.rerank();
    check(score.at(7).rank == 1 && score.at(0).rank == 2, "ties keep the previous order");
}

// 0x807BD374: rows by how far the racer trails the best opponent.
void itemRows() {
    Score balloon(discRules(Game::balloon), individuals());
    check(balloon.itemRow(0) == 1, "level field draws row 1");
    for (unsigned p = 0; p < 6; ++p) balloon.pop(1, 2 + p % 3 * 3 + p / 3);  // racer 1 scores 6
    check(balloon.itemRow(1) == 1, "the leader draws row 1");
    Score close(discRules(Game::balloon), individuals());
    close.pop(1, 2), close.pop(1, 3);
    check(close.itemRow(0) == 1, "two behind with twelve players is row 1");
    close.pop(1, 4);
    check(close.itemRow(0) == 2, "three behind is row 2");
    for (unsigned v = 5; v < 8; ++v) close.pop(1, v);
    check(close.itemRow(0) == 3, "six behind is row 3");
    // Teammates do not count: red racer 0 against blue racers only.
    Score team(discRules(Game::balloon), redBlue());
    team.pop(2, 1), team.pop(2, 3), team.pop(2, 5);
    check(team.itemRow(0) == 1, "a teammate's lead does not change the row");
    Score coin(discRules(Game::coin), individuals());
    coin.collect(4, 3);
    check(coin.itemRow(0) == 1, "three coins behind is row 1");
    coin.collect(4, 1);
    check(coin.itemRow(0) == 2, "four coins behind is row 2");
    coin.collect(4, 4);
    check(coin.itemRow(0) == 3, "eight coins behind is row 3");
}

void roundClock() {
    Clock clock{180000, 0};
    check(clock.elapsedMs() == 0, "GO shows 0");
    clock.update = 2;
    check(clock.elapsedMs() == 16, "second update after GO shows 0:00.016");
    clock.update = 10790;
    check(clock.elapsedMs() == 179996 && !clock.expired() && clock.remainingMs() == 4, "2:59.996 is the last sample");
    clock.update = 10791;
    check(clock.expired() && clock.remainingMs() == 0, "GO + 10791 reaches 3:00");
}

void closing() {
    const auto teams = individuals();
    Score score(discRules(Game::balloon), teams);
    score.pop(0, 1);
    score.close();
    check(!score.pop(0, 1).popped && !score.lose(2).popped && score.at(0).score == 1, "no scoring after the end");
}

void hits() {
    const auto balloon = Game::balloon, coin = Game::coin;
    check(classify({0, 1, 2}, balloon) == HitKind::pop, "shell hit pops");
    check(classify({3, 3, 10}, balloon) == HitKind::loss, "own lightning is a loss");
    check(classify({0, 1, 3}, balloon) == HitKind::steal && classify({0, 1, 13}, balloon) == HitKind::steal, "rams steal");
    check(classify({0, 1, -1}, balloon) == HitKind::none, "status only and rejected hits score nothing");
    // Thunder clouds: a pass never scores, a strike only in Coin Runners and for its last passer.
    check(classify({0, 1, -1, Event::cloudPass}, coin) == HitKind::none, "a cloud pass is not a hit");
    check(classify({0, 1, 17, Event::cloudStrike}, balloon) == HitKind::none, "no balloon for a cloud strike");
    check(classify({0, 1, 17, Event::cloudStrike}, coin) == HitKind::pop, "a passed cloud's strike credits the passer");
    check(classify({1, 1, 17, Event::cloudStrike}, coin) == HitKind::loss, "an own cloud's strike is a loss");
    const auto teams = individuals();
    Score score(discRules(Game::balloon), teams);
    // The item world's entries, by their fields.
    std::vector<race::ItemHit> log{{10, race::ItemObject::greenShell, 2, 5, 2},
                                   {10, race::ItemObject::banana, 5, 5, 0},
                                   {10, race::ItemObject::cloud, 3, 5, -1, race::ItemHit::Event::cloudPass},
                                   {11, race::ItemObject::cloud, 3, 4, 17, race::ItemHit::Event::cloudStrike},
                                   {11, race::ItemObject::redShell, 6, 7, -1}};
    for (const auto& hit : log) score.apply({hit.owner, hit.victim, hit.action, Event(hit.event)});
    check(score.at(2).score == 1 && score.at(5).balloons == 1, "item hits apply");
    check(score.at(3).score == 0 && score.at(4).balloons == 3, "cloud events leave balloons alone");
    check(score.at(6).score == 0 && score.at(7).balloons == 3, "a rejected hit gives no credit");
}

void individualTie() {
    const std::array<Team, entrants> blank{};
    check(!Score(discRules(Game::balloon), blank).teams(), "a value-initialized setup plays individuals");
    const auto teams = individuals();
    Score score(discRules(Game::balloon), teams);
    check(score.result().winner == -1, "all level is a tie");
    score.pop(3, 4);
    check(score.result().winner == 3, "a single leader wins");
    score.pop(6, 4);
    check(score.result().winner == -1, "two leaders tie");
}

// ---------------------------------------------------------------- synthetic arena

using Bytes = std::vector<std::uint8_t>;
using course::Driver;
using course::Position3;

struct Writer {
    Bytes& b;
    void u32(std::size_t at, std::uint32_t v) {
        for (unsigned i = 0; i < 4; ++i) b[at + i] = std::uint8_t(v >> (24 - 8 * i));
    }
    void u16(std::size_t at, std::uint16_t v) { b[at] = std::uint8_t(v >> 8), b[at + 1] = std::uint8_t(v); }
    void f32(std::size_t at, float v) { u32(at, std::bit_cast<std::uint32_t>(v)); }
    void vec(std::size_t at, Position3 v) {
        for (unsigned i = 0; i < 3; ++i) f32(at + 4 * i, v[i]);
    }
};

// One upward road triangle (0,y,0), (4000,y,0), (0,y,4000) in a single 8192 cell from -1000, as in
// check_rescue.
Bytes floorKcl(float y) {
    Bytes b(0x200);
    Writer w{b};
    const std::size_t vertices = 0x40, normals = 0x4c, prisms = 0x7c, tree = 0x8c;
    w.u32(0, vertices), w.u32(4, normals), w.u32(8, prisms - 0x10), w.u32(12, tree);
    w.f32(16, 300);
    for (unsigned i = 0; i < 3; ++i) w.f32(20 + 4 * i, -1000), w.u32(32 + 4 * i, 0xffffe000u);
    w.u32(44, 13), w.u32(48, 0), w.u32(52, 0);
    w.vec(vertices, {0, y, 0});
    const float s = 0.70710678f;
    const Position3 n[4] = {{0, 1, 0}, {0, 0, -1}, {-1, 0, 0}, {s, 0, s}};
    for (unsigned k = 0; k < 4; ++k) w.vec(normals + 12 * k, n[k]);
    w.f32(prisms, 4000 * s);
    w.u16(prisms + 4, 0), w.u16(prisms + 6, 0), w.u16(prisms + 8, 1), w.u16(prisms + 10, 2), w.u16(prisms + 12, 3);
    w.u16(prisms + 14, 0);
    w.u32(tree, 0x80000004u);
    w.u16(tree + 6, 1), w.u16(tree + 8, 0);
    b.resize(tree + 16);
    return b;
}

// A four-wheel kart: one body sphere and two axles.
Bytes vehicleBsp() {
    Bytes b(0x25c);
    Writer w{b};
    w.f32(0, 20);
    w.u16(4, 1), w.vec(8, {0, 50, 0}), w.f32(20, 50);
    w.vec(0x184, {100, 60, 150});
    w.f32(0x19c, 1);
    for (unsigned axle = 0; axle < 2; ++axle) {
        const std::size_t at = 0x1a4 + axle * 0x2c;
        w.u16(at, 1);
        w.f32(at + 4, 1000), w.f32(at + 8, 100), w.f32(at + 12, 40);
        w.vec(at + 16, {60, 0, axle ? -80.f : 80.f});
        w.f32(at + 32, 15), w.f32(at + 36, 15);
    }
    return b;
}

Bytes parameterTable(bool kart) {
    Bytes b(4 + 396);
    Writer w{b};
    w.u32(0, 1);
    if (kart) w.f32(4 + 0x10, 1), w.f32(4 + 0x18, 80), w.f32(4 + 0x180, 1);
    return b;
}

// ObjFlow.bin with the coin's row and its sphere radius.
Bytes coinFlow() {
    Bytes b(2 + 0x74);
    Writer w{b};
    w.u16(0, 1), w.u16(2, 115), w.u16(2 + 0x6c, 60);
    return b;
}

constexpr float floorY = 1000;
constexpr unsigned everyone = (1u << entrants) - 1;

Vec3 startAt(unsigned i) { return {300 + 300 * float(i % 4), floorY + 60, 300 + 400 * float(i / 4)}; }

// Twelve numbered starts on the floor, a two-point arena route and one marker above the floor.
race::CourseRoute arenaRoute(unsigned coins) {
    race::CourseRoute route;
    for (unsigned i = 0; i < entrants; ++i) route.starts.push_back({startAt(i), {0, 0, 0}, std::int16_t(i)});
    route.enemyPoints = {{{500, floorY, 500}, 20, 0, 0, 0}, {{1500, floorY, 1500}, 20, 0, 0, 0}};
    route.enemyGroups = {{0, 2, {255, 255, 255, 255, 255, 255}, {255, 255, 255, 255, 255, 255}, 0}};
    route.respawns = {{{1000, floorY + 2000, 1000}, {0, 90, 0}, 0, 0, 0, 0}};
    for (unsigned k = 0; k < coins; ++k)
        route.objects.push_back({115, 0, startAt(0) + Vec3{float(k) * 10, 0, 0}, {}, {1, 1, 1}, 0xffff, {}, 1});
    return route;
}

// The scene's order for one racing update: begin, the kart update, moved, the item step's hits,
// then the ranks.
struct Field {
    Bytes kcl = floorKcl(floorY), bsp = vehicleBsp(), karts = parameterTable(true), drivers = parameterTable(false);
    Bytes flow = coinFlow();
    race::CourseRoute route;
    course::CoursePhysics physics{kcl};
    course::KartGeometry geometry{bsp};
    course::DriverStats stats{karts, drivers, 0, 0, {}};
    std::vector<Driver> field;
    std::optional<Arena> arena;
    unsigned update{};  // the next update, GO first

    Field(Game game, unsigned coins = 0, std::array<Team, entrants> teams = individuals()) : route(arenaRoute(coins)) {
        Setup setup{.game = game, .teams = teams, .spawns = {}, .seed = 5};
        for (unsigned i = 0; i < entrants; ++i) {
            setup.spawns[i] = i;
            field.emplace_back(physics, geometry, stats, point(startAt(i)), Position3{0, 0, 0}, i);
            field.back().useBattleFalls();
        }
        Rules rules = discRules(game);
        rules.coins.start = coins;
        arena.emplace(route, flow, rules, setup);
        // Settle on the floor before GO.
        for (unsigned u = 0; u < 30; ++u)
            for (auto& driver : field) driver.advance({});
    }
    static Position3 point(Vec3 v) { return {v.x, v.y, v.z}; }

    // One racing update. Humans stand still; the hits score after the karts moved.
    void step(unsigned humans = everyone, std::span<const Hit> hits = {}) {
        std::array<Driver*, entrants> pointers{};
        std::array<course::DriverInput, entrants> inputs{};
        for (unsigned i = 0; i < entrants; ++i) pointers[i] = &field[i];
        arena->begin(pointers, inputs, humans);
        for (auto& input : inputs) input.racing = true;
        Driver::advanceAll(pointers, inputs);
        arena->moved(pointers);
        arena->applyHits(hits);
        arena->rerank();
        ++update;
    }
    // The same with an item world between the kart update and the scoring, in the race scene's
    // order: the stage end closes its actions before its step. users press the item button this
    // update; only active karts use items or are hit. Returns this update's item hits, which
    // have scored.
    std::vector<race::ItemHit> step(race::RaceItems& items, unsigned users, unsigned active = everyone) {
        std::array<Driver*, entrants> pointers{};
        std::array<course::DriverInput, entrants> inputs{};
        for (unsigned i = 0; i < entrants; ++i) pointers[i] = &field[i];
        arena->begin(pointers, inputs, everyone);
        if (arena->finished()) items.endBattleStage();
        for (auto& input : inputs) input.racing = true;
        Driver::advanceAll(pointers, inputs);
        arena->moved(pointers);
        const std::size_t before = items.hits().size();
        items.step(frame, active, users, arena->random(), true);
        std::vector<race::ItemHit> fresh(items.hits().begin() + std::ptrdiff_t(before), items.hits().end());
        arena->applyItemHits(fresh);
        arena->rerank();
        ++update;
        return fresh;
    }
    float y(unsigned i) const { return field[i].state().position[1]; }

    // The item world's view of the field: places in entrant order, all karts upright.
    race::RaceFrame frame = [] {
        race::RaceFrame f{};
        for (unsigned i = 0; i < entrants; ++i) {
            f.racers[i].pose = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
            f.racers[i].place = i + 1;
        }
        return f;
    }();
};

const std::array<Hit, 3> threeHits(unsigned victim) { return {Hit{1, victim, 2}, Hit{2, victim, 0}, Hit{3, victim, 7}}; }

// 0x80581778 onward on a still kart: eliminated at T, it waits 150, shrinks for 20 and holds
// frozen to T + 350, is relocated with three balloons at T + 351 and lowered 0.75 a step, held
// for 140 updates, and drives again from T + 491 (race.tsv: 7861, 8212, 8352 on PAL).
void eliminationDeadlines() {
    Field f(Game::balloon);
    const unsigned victim = 5;
    for (unsigned u = 0; u < 20; ++u) f.step();
    const unsigned T = f.update;
    f.step(everyone, threeHits(victim));
    auto& arena = *f.arena;
    check(arena.out(victim) == Out::waiting && arena.score().at(victim).balloons == 0, "three hits eliminate");
    std::optional<unsigned> shrinking, frozen, relocated, released;
    float lastY = f.y(victim);
    bool still = true, ghost = true, scaleOk = true, lowering = true;
    while (f.update < T + 600 && !released) {
        const unsigned u = f.update;
        f.step();
        if (!shrinking && arena.scale(victim) < 1) shrinking = u;
        if (!frozen && f.field[victim].isFrozen()) frozen = u;
        if (shrinking && u <= T + 170) scaleOk &= arena.scale(victim) == std::max(0.f, 1 - .05f * float(u - T - 150));
        if (frozen && !relocated && !arena.relocated(victim)) still &= f.y(victim) == lastY;
        if (relocated && !released && f.field[victim].rescue() == Driver::Rescue::lowering)
            lowering &= lastY - f.y(victim) == .75f;
        if (!relocated && arena.relocated(victim)) relocated = u;
        if (relocated && !arena.ghosted(victim)) released = u;
        if (relocated && !released) ghost &= arena.ghosted(victim) && f.field[victim].ghosted();
        lastY = f.y(victim);
    }
    check(shrinking == T + 151, "shrinks from 151 updates after the last pop");
    check(frozen == T + 170 && still, "frozen without physics from T + 170");
    check(scaleOk, "shrinks by 0.05 a step");
    check(relocated == T + 351, "relocated at T + 351, got " + std::to_string(relocated.value_or(0) - T));
    check(arena.score().at(victim).balloons == startBalloons && arena.stats(victim).revives == 1, "revived with three");
    check(ghost && lowering, "ghosted while lowered 0.75 a step");
    check(released == T + 491, "released at T + 491, got " + std::to_string(released.value_or(0) - T));
    check(relocated && released && arena.stats(victim).falls == 0, "no fall on the way");
    check(arena.out(victim) == Out::none && !f.field[victim].isFrozen() && !f.field[victim].ghosted(),
          "back in the round");
}

// A kart over no floor falls below zero: in a battle it is relocated 190 updates later
// (0x80573E68). The real fall costs a balloon, or coins as a hit does (0x80539A90).
void realFalls() {
    for (const auto game : {Game::balloon, Game::coin}) {
        Field f(game);
        const unsigned victim = 2;
        f.field[victim].relocate(Field::point({-5000, floorY, -5000}), 0, {.step = 0, .held = 0});
        std::optional<unsigned> below, moved;
        for (unsigned u = 0; u < 600 && !moved; ++u) {
            const unsigned now = f.update;
            f.step();
            if (!below && f.y(victim) < 0) below = now;
            if (f.arena->relocated(victim)) moved = now;
        }
        check(below && moved && *moved - *below == 190, "relocated 190 updates after the first one below zero");
        check(f.arena->stats(victim).falls == 1, "one real fall");
        if (game == Game::balloon) check(f.arena->score().at(victim).balloons == 2, "a real fall loses a balloon");
    }
}

// The CPU route's forced rescue (0x807456C0) moves the kart but costs nothing.
void forcedRescue() {
    // Every route point, marker and start far above the floor: the CPUs are lost at once.
    Field lost(Game::balloon);
    for (auto& p : lost.route.enemyPoints) p.position.y += 20000;
    for (auto& p : lost.route.respawns) p.position.y += 20000;
    for (auto& p : lost.route.starts) p.position.y += 20000;
    lost.arena.emplace(lost.route, lost.flow, discRules(Game::balloon), Setup{.game = Game::balloon, .spawns = [] {
        std::array<unsigned, entrants> s{};
        for (unsigned i = 0; i < entrants; ++i) s[i] = i;
        return s;
    }()});
    const unsigned cpu = 7;
    std::optional<unsigned> moved;
    for (unsigned u = 0; u < 400 && !moved; ++u) {
        lost.step(everyone & ~(1u << cpu));
        if (lost.arena->relocated(cpu)) moved = u;
    }
    check(lost.arena->stats(cpu).rescues >= 1 && moved, "a lost CPU is rescued");
    check(lost.arena->stats(cpu).falls == 0 && lost.arena->score().at(cpu).balloons == startBalloons,
          "a forced rescue costs no balloon");
    check(moved && *moved == 190, "a forced rescue also falls for 190 updates, got " + std::to_string(moved.value_or(0)));
}

// A fall while eliminated pauses the wait; its relocation revives the kart once, with the revive's
// lowering, and cancels the vanish.
void eliminationOverlap() {
    Field f(Game::balloon);
    const unsigned victim = 4;
    for (unsigned u = 0; u < 10; ++u) f.step();
    f.step(everyone, threeHits(victim));
    for (unsigned u = 0; u < 100; ++u) f.step();
    f.field[victim].startFall();
    unsigned relocations = 0, lowered = 0;
    std::optional<unsigned> moved;
    for (unsigned u = 0; u < 700; ++u) {
        f.step();
        if (f.arena->relocated(victim)) ++relocations, moved = u;
        if (moved && f.field[victim].rescue() == Driver::Rescue::lowering) ++lowered;
        if (!moved) check(f.arena->out(victim) == Out::waiting, "a fall holds the wait");
    }
    check(relocations == 1 && moved == 189, "one relocation, at the fall's end");
    check(f.arena->score().at(victim).balloons == startBalloons && f.arena->stats(victim).revives == 1, "revived once");
    check(lowered == 140 && f.arena->out(victim) == Out::none, "the revive's lowering, no vanish after it");
    check(f.arena->stats(victim).eliminations == 1, "one elimination");
}

// Eliminated just before the stage closes: the revive cannot restore the frozen balloons, yet it
// still consumes the elimination, so a later ordinary fall is not a second revive.
void reviveAfterClose() {
    Field f(Game::balloon);
    const unsigned victim = 8;
    while (f.update < 10700) f.step();
    f.step(everyone, threeHits(victim));
    std::vector<Entrant> closing;
    for (unsigned i = 0; i < entrants; ++i) closing.push_back(f.arena->score().at(i));
    std::optional<unsigned> moved, released;
    unsigned lowered = 0;
    while (f.update < 11400 && !released) {
        f.step();
        if (!moved && f.arena->relocated(victim)) moved = f.update;
        if (moved && f.field[victim].rescue() == Driver::Rescue::lowering) ++lowered;
        if (moved && !f.arena->ghosted(victim)) released = f.update;
    }
    check(f.arena->finished() && moved && released && lowered == 140, "revived after the close with the 140 lowering");
    check(f.arena->stats(victim).revives == 1 && f.arena->out(victim) == Out::none, "one revive");
    f.field[victim].startFall();
    unsigned relocations = 0;
    bool ghost = false;
    for (unsigned u = 0; u < 400; ++u) {
        f.step();
        relocations += f.arena->relocated(victim);
        ghost |= f.arena->ghosted(victim) || f.field[victim].ghosted();
    }
    check(relocations == 1 && !ghost, "an ordinary fall after the revive: no ghost and no second release");
    check(f.arena->stats(victim).revives == 1 && f.arena->stats(victim).eliminations == 1, "still one revive");
    bool frozen = f.arena->score().at(victim).balloons == 0;
    for (unsigned i = 0; i < entrants; ++i) {
        const auto& now = f.arena->score().at(i);
        frozen &= now.balloons == closing[i].balloons && now.score == closing[i].score && now.rank == closing[i].rank;
    }
    check(frozen, "the closed points, balloons and ranks stay frozen");
}

// Ranks and item rows follow every change of the update: the hits after the karts moved.
void sameTickRanks() {
    Field f(Game::balloon);
    for (unsigned u = 0; u < 5; ++u) f.step();
    const std::array<Hit, 3> hits{Hit{9, 1, 2}, Hit{9, 2, 2}, Hit{9, 3, 2}};
    f.step(everyone, hits);
    check(f.arena->score().at(9).rank == 1 && f.arena->score().at(0).rank == 2, "the scorer leads in the same update");
    check(f.arena->score().itemRow(0) == 2 && f.arena->score().itemRow(9) == 1, "item rows from the same scores");
}

// The stage ends before the update's hooks: nothing scores and no coin leaves the field after it.
void stageEnd(Game game) {
    Field f(game, game == Game::coin ? 6 : 0);
    const unsigned last = 10790 + f.arena->score().rules().endDelay;
    // Keep the karts away from the coins until the end.
    f.field[0].relocate(Field::point({2500, floorY + 100, 800}), 0, {.step = 0, .held = 0});
    while (f.update <= last) f.step();
    check(!f.arena->finished() && f.arena->score().scoring(), "scoring through the last update");
    f.step(everyone, threeHits(6));
    check(f.arena->finished() && f.arena->score().at(1).score == 0 && f.arena->score().at(6).balloons ==
                                                                          (game == Game::balloon ? 3u : 0u),
          "hits after the end score nothing");
    if (game == Game::coin) {
        const auto before = f.arena->coins().size();
        f.field[0].relocate(Field::point(startAt(0)), 0, {.step = 0, .held = 0});
        for (unsigned u = 0; u < 60; ++u) f.step();
        check(f.arena->coins().size() == before && f.arena->score().at(0).coins == 0, "no pickups after the end");
    }
}

// Coins at GO, picked up by a kart that touches them, dropped and scattered by a hit.
void coinPickups() {
    Field f(Game::coin, 4);
    check(f.arena->coins().size() == 4, "coins at GO");
    f.step();
    check(f.arena->score().at(0).coins == 4 && f.arena->stats(0).pickups == 4, "the kart on the coins takes them");
    // Away from the placements, which the field refills.
    f.field[0].relocate(Field::point({2500, floorY + 100, 800}), 0, {.step = 0, .held = 0});
    f.step();
    const unsigned held = f.arena->score().at(0).coins;
    const std::array<Hit, 1> hit{Hit{3, 0, 2}};
    f.step(everyone, hit);
    unsigned dropped = 0;
    for (const auto& coin : f.arena->coins()) dropped += coin.dropped;
    check(held == 4 && f.arena->score().at(0).coins == 1 && dropped == 3, "a hit drops three onto the field");
}

// The scene's battle field on a real arena: one course for the twelve drivers, at their numbered
// starts, the arena steering every CPU.
struct RealRound {
    race::CourseRoute route;
    course::CoursePhysics physics;
    std::vector<Driver> field;
    std::optional<Arena> arena;

    RealRound(const course::CourseAssets& assets, bool retro, Game game, std::uint64_t seed)
        : route(race::readRoute(assets.kmp())),
          physics(assets.kcl(), course::loadCourseObjects(assets, route, retro, {0, assets.courseId})) {
        Setup setup{.game = game, .teams = individuals(), .spawns = {}, .seed = seed};
        race::cpu::Random draw{seed};
        setup.spawns = shuffledSpawns(draw);
        const auto& kartParam = assets.common.at("kartParam.bin");
        for (unsigned i = 0; i < entrants; ++i) {
            const unsigned vehicle = i % 3 ? 1u : 19u;
            const auto& start = arenaStart(route, setup.spawns[i]);
            field.emplace_back(physics,
                               course::KartGeometry(assets.common.at(std::string(course::vehicleBsp(vehicle))),
                                                    assets.common.at("bikePartsDispParam.bin"), vehicle, kartParam),
                               course::DriverStats(kartParam, assets.common.at("driverParam.bin"), vehicle, i, {.8f}, 0,
                                                   true, retro),
                               Position3{start.position.x, start.position.y, start.position.z},
                               Position3{start.rotation.x, start.rotation.y, start.rotation.z}, i);
            field.back().useBattleFalls();
        }
        arena.emplace(route, *assets.find("ObjFlow.bin"), loadRules(assets, game, retro), setup);
    }

    void step() {
        std::array<Driver*, entrants> pointers{};
        std::array<course::DriverInput, entrants> inputs{};
        for (unsigned i = 0; i < entrants; ++i) pointers[i] = &field[i];
        auto clock = physics.clock();
        ++clock.updates;
        clock.raceTimer = int(course::ObjectClock::raceStage + arena->clock().update);
        physics.advance(clock);
        arena->begin(pointers, inputs, 0);
        for (auto& input : inputs) input.racing = true;
        Driver::advanceAll(pointers, inputs);
        arena->moved(pointers);
        arena->rerank();
    }
};

// ---------------------------------------------------------------- damage reactions

// Six empty item tables, enough for held items without boxes.
Bytes itemSlots() {
    Bytes slot{6};
    for (unsigned t = 0; t < 6; ++t) {
        slot.push_back(12), slot.push_back(std::uint8_t(race::itemKinds));
        slot.resize(slot.size() + 12 * race::itemKinds);
    }
    return slot;
}

race::RaceItems battleItems(const Field& f, bool battle, std::initializer_list<unsigned> lightning) {
    race::ItemRules rules;
    rules.boxes = false;
    rules.battle = battle;
    for (const unsigned racer : lightning) rules.held[racer] = race::Item::lightning;
    return race::RaceItems(f.route, itemSlots(), f.flow, false, rules);
}

std::string name(Game game, const char* what) { return std::string(game == Game::coin ? "coin: " : "balloon: ") + what; }

int actionOf(std::span<const race::ItemHit> hits, unsigned victim) {
    for (const auto& hit : hits)
        if (hit.victim == victim) return hit.action;
    return -2;
}

// PlayerSub14_update (0x805675DC): in a battle a running action keeps going whatever ranks higher,
// so the refused reaction scores nothing, and the kart takes the next one once it has ended. A
// Grand Prix replaces it by priority.
void actionGates() {
    {
        Field f(Game::balloon);
        auto items = battleItems(f, false, {0});
        check(items.courseHit(1, race::action::spin), "race: the spin starts");
        const auto hits = f.step(items, 1);
        check(actionOf(hits, 1) == race::action::lightning && items.status(1).action.id() == race::action::lightning,
              "race: lightning (priority 3) replaces the spin (1)");
    }
    Field f(Game::balloon);
    auto items = battleItems(f, true, {0, 2});
    check(items.courseHit(1, race::action::spin), "battle: an idle kart takes the spin");
    auto hits = f.step(items, 1);
    check(actionOf(hits, 1) == -1 && actionOf(hits, 2) == race::action::lightning,
          "battle: the running kart refuses the higher lightning, an idle one takes it");
    check(items.status(1).action.id() == race::action::spin && !items.status(1).press.active(),
          "battle: the spin keeps running, no press");
    const auto& one = f.arena->score().at(1);
    check(one.balloons == 3 && one.score == 0 && f.arena->score().at(2).balloons == 2 &&
              f.arena->score().at(0).score == 10,
          "battle: the refused hit scores nothing, the ten others pop");
    // The spin's lock ends with the spin, then the kart takes a new action and loses a balloon.
    unsigned locked = 1, guard = 0;
    while (items.status(1).action.active() && guard++ < 200) {
        f.step(items, 0);
        locked += items.drive(1).action.locked;
    }
    race::KartAction alone;
    alone.start(race::action::spin);
    unsigned single = 0;
    while (alone.active()) single += alone.update(true).locked;
    check(locked == single, "battle: locked for the spin only, " + std::to_string(locked));
    f.step(items, 0);
    check(!items.drive(1).action.locked, "battle: no lock left");
    while (items.status(2).action.active() && guard++ < 400) f.step(items, 0);
    hits = f.step(items, 1u << 2);
    check(actionOf(hits, 1) == race::action::lightning && f.arena->score().at(1).balloons == 2 &&
              f.arena->score().at(2).score == 11,
          "battle: after the spin ended a new action takes a balloon, every idle kart pops");
}

// From the update the stage ends (Arena::finished) no kart starts an action, also on that first
// update. Coin Runners still scores the update the timer reaches its limit; the stage ends one later.
// Running actions finish.
void closedActions(Game game) {
    Field f(game, game == Game::coin ? 6 : 0);
    auto items = battleItems(f, true, {3, 5, 6});
    f.step(items, 0);
    f.field[0].relocate(Field::point({2500, floorY + 100, 800}), 0, {.step = 0, .held = 0});
    while (f.update < 10791) f.step(items, 0);
    check(f.arena->score().scoring() && items.courseHit(4, race::action::spin) &&
              items.status(4).action.active(),
          name(game, "the last scoring update takes an action"));
    const auto before = f.arena->score().at(0);
    // Update 10791, the timer's limit. Racer 5 sits it out to use its lightning next.
    auto hits = f.step(items, 1u << 3, everyone & ~(1u << 5));
    check(f.arena->clock().expired(), name(game, "time up"));
    if (game == Game::coin) {
        check(!f.arena->finished() && actionOf(hits, 0) == race::action::lightning &&
                  f.arena->score().at(0).coins + 3 == before.coins,
              name(game, "time up, still open: the lightning drops coins"));
        hits = f.step(items, 1u << 5);
    }
    // The first closed update.
    check(f.arena->finished() && !hits.empty(), name(game, "closed with hits"));
    bool refused = true;
    for (const auto& hit : hits) refused &= hit.action == -1;
    check(refused, name(game, "first closed update: every reaction refused"));
    check(!items.courseHit(3, race::action::spin) && !items.status(3).action.active(),
          name(game, "closed: an idle kart takes nothing"));
    check(items.status(4).action.active() && items.drive(4).action.locked,
          name(game, "closed: the running spin goes on"));
    std::vector<Entrant> closing;
    for (unsigned i = 0; i < entrants; ++i) closing.push_back(f.arena->score().at(i));
    for (unsigned u = 0; u < 400; ++u) f.step(items, 0);
    check(!items.status(4).action.active() && !items.drive(4).action.locked, name(game, "closed: the spin ended"));
    hits = f.step(items, 1u << 6);
    refused = !hits.empty();
    for (const auto& hit : hits) refused &= hit.action == -1;
    bool frozen = true;
    for (unsigned i = 0; i < entrants; ++i) {
        const auto& now = f.arena->score().at(i);
        frozen &= now.balloons == closing[i].balloons && now.score == closing[i].score && now.coins == closing[i].coins;
        frozen &= !items.status(i).action.active() && !items.status(i).press.active();
    }
    check(refused && frozen, name(game, "later: refused, no lock, press or points"));
}

void files(const std::filesystem::path& filesDir, const std::filesystem::path& modDir) {
    const bool retro = !modDir.empty();
    const auto list = course::battleArenas(filesDir, modDir);
    const unsigned count = course::battleArenaCount(filesDir, modDir);
    check(count == (retro ? 40u : 10u) && list.size() == count, "arena count");
    std::set<std::string> archives;
    unsigned sands = 0;
    for (unsigned arena = 0; arena < count; ++arena) {
        const auto assets = course::loadBattle(filesDir, modDir, arena);
        const std::string label = std::to_string(arena) + " " + assets.archive;
        archives.insert(assets.archive);
        check(!assets.name.empty() && assets.courseId >= 32 && assets.courseId <= 41, label + " name and slot");
        check(list[arena].name == assets.name && list[arena].courseId == assets.courseId, label + " in the stage list");
        const auto route = race::readRoute(assets.kmp());
        std::set<unsigned> numbers;
        for (unsigned n = 0; n < entrants; ++n) {
            const auto& start = arenaStart(route, n);
            numbers.insert(unsigned(start.player));
            check(start.position.y > 0, label + " start above zero");
        }
        check(numbers.size() == entrants, label + " twelve numbered starts");
        check(!route.enemyPoints.empty() && !route.enemyGroups.empty(), label + " enemy route");
        for (const auto& p : route.enemyPoints) check(p.position.y > 0, label + " ENPT above zero");
        for (const auto& p : route.respawns) check(p.position.y > 0, label + " JGPT above zero");
        for (const auto game : {Game::balloon, Game::coin}) {
            const auto rules = loadRules(assets, game, retro);
            check(rules.timeLimitMs == 180000, label + " three minutes");
            if (game == Game::coin) {
                unsigned placements = 0;
                for (const auto& object : route.objects) placements += object.id == 115 && (object.presence & 1);
                // Retro arenas may hold fewer placements than the start count (wGC 19 for 28).
                check(placements > 0 && rules.coins.start > 0, label + " coin placements");
            }
        }
        unsigned boxes = 0, moving = 0, coins = 0;
        const race::CourseObject* sand = nullptr;
        for (const auto& object : route.objects) {
            if (!(object.presence & 1)) continue;
            boxes += object.id == 101 || object.id == 118;
            moving += object.id == 118;
            coins += object.id == 115;
            if (object.id == 524) sand = &object;
        }
        check(boxes > 0, label + " item boxes");
        if (sand) {
            // Thwomp Desert: the quicksand's first setting 0, ten 118 boxes and 80 coins.
            ++sands;
            check(sand->settings[0] == 0 && moving == 10 && coins == 80, label + " quicksand arena");
        }
    }
    check(archives.size() == count, "distinct archives");
    check(sands == 1, "one quicksand arena");
    // Rules files: the disc's and Retro Rewind's two renamed copies.
    const auto first = course::loadBattle(filesDir, modDir, 0);
    const auto disc = loadRules(first, Game::balloon, false);
    check(disc.score.pop == 1 && disc.score.eliminated == -1 && disc.score.popped == 0, "minigame.kmg deltas");
    const auto coin = loadRules(first, Game::coin, false);
    check(coin.coins.hitPercent == 50 && coin.coins.hitMinimum == 3 && coin.coins.steal == 3 && coin.endDelay == 1,
          "minigame.kmg coin values");
    if (retro) {
        const auto own = loadRules(first, Game::balloon, true);
        check(own.score.popped == -1 && own.score.lastPop == 1, "Rinigame.kmg deltas");
        const auto elimination = loadRules(first, Game::balloon, true, true);
        check(elimination.score.pop == 0 && elimination.score.popped == -1, "Einigame.kmg deltas");
        check(loadRules(first, Game::coin, true).endDelay == 46, "Retro Coin Runners ends 46 updates late");
    }
    // The battle item tables: 6 and 7 for balloons, 8 and 9 for coins, three rows each.
    for (const bool coins : {false, true}) {
        const auto route = race::readRoute(first.kmp());
        race::ItemRules rules;
        rules.humanTable = coins ? 8 : 6;
        rules.cpuTable = coins ? 9 : 7;
        rules.battle = true;
        race::RaceItems items(route, first.common.at(retro ? "ItemSlotRR.bin" : "ItemSlot.bin"),
                              *first.find("ObjFlow.bin"), retro, rules);
        check(!items.boxes().empty(), "battle item tables load with the arena's boxes");
    }
    // A short round with every entrant on the arena route, both games.
    for (const auto game : {Game::balloon, Game::coin}) {
        RealRound round(first, retro, game, 7);
        std::set<std::array<int, 3>> places;
        for (const auto& driver : round.field) {
            const auto& p = driver.state().position;
            places.insert({int(p[0]), int(p[1]), int(p[2])});
        }
        check(places.size() == entrants, "twelve distinct start positions");
        if (game == Game::coin) {
            unsigned placements = 0;
            for (const auto& object : round.route.objects) placements += object.id == 115 && (object.presence & 1);
            check(round.arena->coins().size() == std::min(placements, round.arena->score().rules().coins.start),
                  "coins at GO");
        }
        std::array<Vec3, entrants> starts{};
        for (unsigned i = 0; i < entrants; ++i) {
            const auto& p = round.field[i].state().position;
            starts[i] = {p[0], 0, p[2]};
        }
        for (unsigned u = 0; u < 600; ++u) round.step();
        float moved = 0;
        for (unsigned i = 0; i < entrants; ++i) {
            const auto& p = round.field[i].state().position;
            moved = std::max(moved, length(Vec3{p[0], 0, p[2]} - starts[i]));
        }
        check(moved > 1000, "arena CPUs drive away from their starts");
    }
}

}  // namespace

int main(int argc, char** argv) try {
    balloons();
    teams();
    retroRules();
    coins();
    ranks();
    roundClock();
    itemRows();
    closing();
    hits();
    individualTie();
    eliminationDeadlines();
    realFalls();
    forcedRescue();
    eliminationOverlap();
    reviveAfterClose();
    sameTickRanks();
    stageEnd(Game::balloon);
    stageEnd(Game::coin);
    coinPickups();
    actionGates();
    closedActions(Game::balloon);
    closedActions(Game::coin);
    if (argc > 1) files(argv[1], argc > 2 ? argv[2] : "");
    std::printf(failures ? "check_battle: %d failures\n" : "check_battle: all passed\n", failures);
    return failures ? 1 : 0;
} catch (const std::exception& e) {
    std::printf("check_battle: %s\n", e.what());
    return 1;
}
