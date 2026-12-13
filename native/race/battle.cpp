#include "battle.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <numeric>
#include <stdexcept>
#include <string>

#include "course_objects.hpp"

namespace native::battle {
namespace {

using View = std::span<const std::uint8_t>;

constexpr std::uint16_t coinId = 115;

int signedHalf(View data, std::size_t offset) {
    if (offset + 2 > data.size()) throw std::runtime_error("Truncated minigame.kmg");
    return std::int16_t(std::uint16_t(data[offset] << 8 | data[offset + 1]));
}

unsigned count(View data, std::size_t offset) {
    const int value = signedHalf(data, offset);
    if (value < 0) throw std::runtime_error("Negative count in minigame.kmg");
    return unsigned(value);
}

course::Position3 point(Vec3 v) { return {v.x, v.y, v.z}; }
Vec3 vector(course::Position3 p) { return {p[0], p[1], p[2]}; }
float planar(Vec3 a, Vec3 b) { return std::hypot(a.x - b.x, a.z - b.z); }

// ObjFlow.bin rows are 0x74 bytes: the identifier, then the sphere radius at +0x6c.
float flowRadius(View data, std::uint16_t id) {
    if (data.size() < 2) throw std::runtime_error("Missing ObjFlow.bin");
    const unsigned rows = unsigned(data[0]) << 8 | data[1];
    if (data.size() < 2 + 0x74 * std::size_t(rows)) throw std::runtime_error("Truncated ObjFlow.bin");
    for (unsigned i = 0; i < rows; ++i) {
        const auto row = 2 + 0x74 * std::size_t(i);
        if ((unsigned(data[row]) << 8 | data[row + 1]) == id) return float(unsigned(data[row + 0x6c]) << 8 | data[row + 0x6d]);
    }
    throw std::runtime_error("ObjFlow.bin has no row for object " + std::to_string(id));
}

// Kart pivots stand this far from a coin's centre when they touch it (an approximation of the
// kart hull's 70 unit margin plus its body).
constexpr float kartReach = 100;
// Inferred CPU route constants: reach a point within this horizontal distance, look for a nearer
// point after this many updates without one, and force a rescue when still stuck (the original's
// battle AI is not ported; its forced rescue, 0x807456C0, costs nothing).
constexpr float pointReach = 800;
constexpr unsigned retargetAfter = 400, rescueAfter = 900, slowLimit = 240;
// Points narrower than this (ENPT width scale) are taken at a capped base speed (inferred).
constexpr float narrowScale = 15, narrowSpeed = 40, turnCosine = .7f;
// A kart this far below the lowest route point, marker or start has left the arena.
constexpr float belowFloor = 5000;
// Dropped coins scatter around the victim and stay out of reach for a moment (approximation).
constexpr float dropRadius = 300;
constexpr unsigned dropGrace = 60;

}  // namespace

// ---------------------------------------------------------------- rules

Rules readRules(View kmg, Game game, unsigned courseId, unsigned players) {
    if (kmg.size() < 0x718 || std::string_view(reinterpret_cast<const char*>(kmg.data()), 4) != "RKMG")
        throw std::runtime_error("Expected an RKMG minigame file");
    if (courseId < 32 || courseId > 41) throw std::out_of_range("Battle rules need a battle slot");
    if (players < 2 || players > entrants) throw std::out_of_range("Battle rules need 2 to 12 players");
    // Tables hold one row of eleven player counts (2 to 12) per battle slot.
    const auto cell = [&](std::size_t table) { return table + 22 * (courseId - 32) + 2 * (players - 2); };
    Rules rules;
    rules.game = game;
    rules.players = players;
    rules.timeLimitMs = 1000 * count(kmg, cell(game == Game::balloon ? 16 : 476));
    rules.score = {signedHalf(kmg, 456), signedHalf(kmg, 458), signedHalf(kmg, 460),
                   signedHalf(kmg, 462), signedHalf(kmg, 464), signedHalf(kmg, 466)};
    rules.coins = {count(kmg, cell(1136)), count(kmg, cell(916)), count(kmg, cell(1356)), count(kmg, cell(1576)),
                   count(kmg, 1814),       count(kmg, 1810),      count(kmg, 1812)};
    rules.endDelay = game == Game::coin ? 1 : 0;
    return rules;
}

std::string_view rulesFile(bool retro, bool elimination) {
    return !retro ? "minigame.kmg" : elimination ? "Einigame.kmg" : "Rinigame.kmg";
}

Rules loadRules(const course::CourseAssets& assets, Game game, bool retro, bool elimination, unsigned players) {
    const auto name = rulesFile(retro, elimination);
    const auto* file = assets.find(name);
    if (!file) throw std::runtime_error("Missing " + std::string(name));
    auto rules = readRules(*file, game, assets.courseId, players);
    if (retro && game == Game::coin) rules.endDelay = 46;
    return rules;
}

unsigned Clock::elapsedMs() const {
    // The race timer truncates a single-precision product (laps.cpp).
    const unsigned frames = update ? update - 1 : 0;
    const float time = float(frames) * (1000.f / 59.94f);
    return time >= 29'999'996.f ? 5'999'999 : unsigned(time);
}

// ---------------------------------------------------------------- scoring

HitKind classify(Hit hit, Game game) {
    if (hit.action < 0 || hit.event == Event::cloudPass) return HitKind::none;
    if (hit.event == Event::cloudStrike) {
        if (game != Game::coin) return HitKind::none;
        return hit.owner == hit.victim ? HitKind::loss : HitKind::pop;
    }
    if (hit.action == 3 || hit.action == 6 || hit.action == 13) return hit.owner == hit.victim ? HitKind::none : HitKind::steal;
    return hit.owner == hit.victim ? HitKind::loss : HitKind::pop;
}

Score::Score(const Rules& rules, std::span<const Team> teams) : rule(rules), field(teams.size()), order(teams.size()) {
    if (teams.empty() || teams.size() > entrants) throw std::out_of_range("Battle needs 1 to 12 entrants");
    for (unsigned i = 0; i < field.size(); ++i) {
        field[i].team = teams[i];
        field[i].balloons = rule.game == Game::balloon ? startBalloons : 0;
        field[i].rank = i + 1;
    }
    std::iota(order.begin(), order.end(), 0u);
}

bool Score::sameTeam(unsigned a, unsigned b) const {
    const auto team = field.at(a).team;
    return team != Team::none && team == field.at(b).team;
}

void Score::add(unsigned racer, int delta) { field.at(racer).score = std::max(0, field.at(racer).score + delta); }

Change Score::takeBalloon(unsigned victim) {
    auto& entrant = field.at(victim);
    --entrant.balloons;
    return {.popped = true, .eliminated = entrant.balloons == 0};
}

unsigned Score::dropCoins(unsigned victim, unsigned coins) {
    auto& entrant = field.at(victim);
    const unsigned dropped = std::min(coins, entrant.coins);
    entrant.coins -= dropped;
    entrant.score = int(entrant.coins);
    return dropped;
}

// 0x80539A90: the percentage of the coins, rounded up, and at least the minimum.
unsigned Score::coinLoss(unsigned victim) const {
    const unsigned held = field.at(victim).coins;
    return std::max((held * rule.coins.hitPercent + 99) / 100, rule.coins.hitMinimum);
}

Change Score::pop(unsigned attacker, unsigned victim) {
    if (closed) return {};
    if (rule.game == Game::coin) return {.dropped = dropCoins(victim, coinLoss(victim))};
    if (!field.at(victim).balloons) return {};
    const bool team = sameTeam(attacker, victim);
    const auto change = takeBalloon(victim);
    add(attacker, team ? rule.score.teamPop : rule.score.pop);
    add(victim, team ? rule.score.teamPopped : rule.score.popped);
    if (change.eliminated && !team) {
        add(attacker, rule.score.lastPop);
        add(victim, rule.score.eliminated);
    }
    return change;
}

Change Score::steal(unsigned victim, unsigned thief) {
    if (closed || victim == thief || sameTeam(victim, thief)) return {};
    auto& from = field.at(victim);
    auto& to = field.at(thief);
    if (rule.game == Game::coin) {
        const unsigned moved = std::min(rule.coins.steal, from.coins);
        from.coins -= moved;
        to.coins += moved;
        from.score = int(from.coins);
        to.score = int(to.coins);
        return {.moved = moved};
    }
    // The thief must still hold balloons, and an eliminated victim has none to give.
    if (!to.balloons || !from.balloons) return {};
    auto change = takeBalloon(victim);
    if (to.balloons < maxBalloons) ++to.balloons, change.moved = 1;
    add(victim, rule.score.popped);
    add(thief, rule.score.pop);
    if (change.eliminated) {
        add(victim, rule.score.eliminated);
        add(thief, rule.score.lastPop);
    }
    return change;
}

Change Score::lose(unsigned racer) {
    if (closed) return {};
    if (rule.game == Game::coin) return {.dropped = dropCoins(racer, coinLoss(racer))};
    if (!field.at(racer).balloons) return {};
    const auto change = takeBalloon(racer);
    add(racer, rule.score.popped);
    if (change.eliminated) add(racer, rule.score.eliminated);
    return change;
}

Change Score::apply(Hit hit) {
    if (hit.owner >= field.size() || hit.victim >= field.size()) throw std::out_of_range("Hit outside the battle field");
    switch (classify(hit, rule.game)) {
        case HitKind::pop: return pop(hit.owner, hit.victim);
        case HitKind::steal: return steal(hit.victim, hit.owner);
        case HitKind::loss: return lose(hit.victim);
        case HitKind::none: break;
    }
    return {};
}

void Score::revive(unsigned racer) {
    if (!closed && rule.game == Game::balloon) field.at(racer).balloons = startBalloons;
}

void Score::collect(unsigned racer, unsigned coins) {
    if (closed || rule.game != Game::coin) return;
    auto& entrant = field.at(racer);
    entrant.coins += coins;
    entrant.score = int(entrant.coins);
}

unsigned Score::itemRow(unsigned racer) const {
    int best = 0;
    for (unsigned i = 0; i < field.size(); ++i) {
        if (sameTeam(i, racer)) continue;
        best = std::max(best, rule.game == Game::coin ? int(field[i].coins) : field[i].score);
    }
    const int behind = best - (rule.game == Game::coin ? int(field.at(racer).coins) : field.at(racer).score);
    const unsigned players = unsigned(field.size());
    const int close = rule.game == Game::coin ? 3 : players > 8 ? 2 : 1;
    const int far = rule.game == Game::coin ? 7 : players > 8 ? 5 : players > 4 ? 4 : 3;
    return behind <= close ? 1 : behind <= far ? 2 : 3;
}

void Score::rerank() {
    std::stable_sort(order.begin(), order.end(), [&](unsigned a, unsigned b) { return field[a].score > field[b].score; });
    for (unsigned i = 0; i < order.size(); ++i) field[order[i]].rank = i + 1;
}

RoundResult Score::result() const {
    RoundResult result;
    result.teams = teams();
    for (unsigned i = 0; i < field.size(); ++i) {
        result.points[i] = field[i].score;
        if (field[i].team != Team::none) result.teamPoints[unsigned(field[i].team) - 1] += field[i].score;
    }
    if (result.teams) {
        const auto [red, blue] = result.teamPoints;
        result.winner = red > blue ? 0 : blue > red ? 1 : -1;
    } else {
        const auto best = std::max_element(result.points.begin(), result.points.begin() + field.size());
        if (std::count(result.points.begin(), result.points.begin() + field.size(), *best) == 1)
            result.winner = int(best - result.points.begin());
    }
    return result;
}

// ---------------------------------------------------------------- arena

const race::StartPoint& arenaStart(const race::CourseRoute& route, unsigned number) {
    for (const auto& start : route.starts)
        if (start.player == int(number)) return start;
    throw std::runtime_error("Arena has no start numbered " + std::to_string(number));
}

std::array<unsigned, entrants> shuffledSpawns(race::cpu::Random& random) {
    std::array<unsigned, entrants> spawns{};
    std::iota(spawns.begin(), spawns.end(), 0u);
    for (unsigned i = entrants - 1; i > 0; --i) std::swap(spawns[i], spawns[random.below(i + 1)]);
    return spawns;
}

Arena::Arena(const race::CourseRoute& route, View objFlow, const Rules& rules, const Setup& chosen)
    : map(route),
      setup(chosen),
      scores(rules, std::span<const Team>(chosen.teams).first(rules.players)),
      timer{rules.timeLimitMs, 0},
      stream{chosen.seed},
      karts(rules.players) {
    if (map.enemyPoints.empty() || map.enemyGroups.empty()) throw std::runtime_error("Arena has no enemy route");
    // Arena routes join groups at either end: a group's next groups meet its last point and its
    // previous groups its first, each at whichever of their ends is nearer.
    neighbours.assign(map.enemyPoints.size(), {});
    auto join = [&](unsigned a, unsigned b) {
        if (a == b || a >= neighbours.size() || b >= neighbours.size()) return;
        if (std::find(neighbours[a].begin(), neighbours[a].end(), b) == neighbours[a].end()) neighbours[a].push_back(b);
        if (std::find(neighbours[b].begin(), neighbours[b].end(), a) == neighbours[b].end()) neighbours[b].push_back(a);
    };
    for (const auto& group : map.enemyGroups) {
        if (!group.count) continue;
        const unsigned first = group.start, last = group.start + group.count - 1u;
        for (unsigned p = first; p < last; ++p) join(p, p + 1);
        for (const auto& [end, links] : {std::pair{last, group.next}, std::pair{first, group.previous}})
            for (const unsigned link : links) {
                if (link >= map.enemyGroups.size() || !map.enemyGroups[link].count) continue;
                const auto& other = map.enemyGroups[link];
                const unsigned head = other.start, tail = other.start + other.count - 1u;
                if (end >= map.enemyPoints.size() || tail >= map.enemyPoints.size()) continue;
                const Vec3 here = map.enemyPoints[end].position;
                const bool nearHead =
                    length(map.enemyPoints[head].position - here) <= length(map.enemyPoints[tail].position - here);
                join(end, nearHead ? head : tail);
            }
    }
    floorY = INFINITY;
    for (const auto& p : map.enemyPoints) floorY = std::min(floorY, p.position.y);
    for (const auto& p : map.respawns) floorY = std::min(floorY, p.position.y);
    for (const auto& p : map.starts) floorY = std::min(floorY, p.position.y);
    floorY -= belowFloor;
    for (unsigned i = 0; i < karts.size(); ++i) {
        positions[i] = arenaStart(map, setup.spawns[i]).position;
        karts[i].walker.point = nearestPoint(positions[i]);
    }
    if (rules.game == Game::coin) {
        coinReach = flowRadius(objFlow, coinId) + kartReach;
        for (unsigned i = 0; i < map.objects.size(); ++i)
            if (map.objects[i].id == coinId && (map.objects[i].presence & 1))
                field.push_back({map.objects[i].position, int(i), false, 0});
        spawnCoins(rules.coins.start);
    }
}

unsigned Arena::nearestPoint(Vec3 position) const {
    unsigned best = 0;
    float distance = INFINITY;
    for (unsigned i = 0; i < map.enemyPoints.size(); ++i) {
        const float d = length(map.enemyPoints[i].position - position);
        if (d < distance) distance = d, best = i;
    }
    return best;
}

// A random neighbour other than the point it came from, turning back only at a dead end.
unsigned Arena::nextPoint(Walker& walker) {
    const auto& around = neighbours[walker.point];
    std::array<unsigned, 16> choices{};
    unsigned options = 0;
    for (const unsigned n : around)
        if (n != walker.previous && options < choices.size()) choices[options++] = n;
    const unsigned chosen = options ? choices[stream.below(options)] : around.empty() ? walker.point : around.front();
    walker.previous = walker.point;
    return chosen;
}

course::DriverInput Arena::steer(unsigned racer, course::Driver& driver) {
    auto& kart = karts[racer];
    auto& walker = kart.walker;
    const auto& state = driver.state();
    const Vec3 position = vector(state.position);
    const Vec3 aim = map.enemyPoints[walker.point].position;
    // Reached within the radius, or passed: beyond the plane through the point across the
    // segment from the previous one, as the race route's reach test does.
    bool passed = false;
    if (walker.previous < map.enemyPoints.size()) {
        const Vec3 along = aim - map.enemyPoints[walker.previous].position;
        passed = dot(Vec3{position.x - aim.x, 0, position.z - aim.z}, Vec3{along.x, 0, along.z}) > 0;
    }
    if (planar(position, aim) < pointReach || passed) {
        walker.point = nextPoint(walker);
        walker.sinceAdvance = 0;
        ++kart.stats.advances;
    } else if (++walker.sinceAdvance == retargetAfter) {
        walker.point = nearestPoint(position);
        ++kart.stats.retargets;
    }
    walker.slow = std::abs(state.speed) < 5 ? walker.slow + 1 : 0;
    const bool rescuing = driver.rescue() != course::Driver::Rescue::none || driver.inCannon();
    // Far below every route point and marker no course floor is left.
    const bool lost = position.y < floorY;
    if (!rescuing && (lost || walker.sinceAdvance >= rescueAfter || walker.slow >= slowLimit)) {
        driver.startFall();
        kart.forced = driver.rescue() == course::Driver::Rescue::falling;
        walker.sinceAdvance = walker.slow = 0;
        ++kart.stats.rescues;
    }
    course::DriverInput input;
    input.accelerate = true;
    const auto& target = map.enemyPoints[walker.point];
    input.cpu = course::CpuInput{.target = point(target.position)};
    // Slow down for narrow points and for targets well off the heading, so the kart turns in
    // instead of circling them (inferred; the original speed controller is not ported).
    const Vec3 toward = normalized(Vec3{target.position.x - position.x, 0, target.position.z - position.z});
    const Vec3 heading = normalized(Vec3{state.forward[0], 0, state.forward[2]});
    if (target.scale < narrowScale || dot(toward, heading) < turnCosine) input.cpu->speedCap = narrowSpeed;
    return input;
}

// The nearest JGPT to where the kart left the course, or its own start without markers. Battle
// respawns take the marker itself, as the original's choice of marker and lane is not ported. A
// kart without balloons comes back revived: three balloons, lowered slower and for longer, and
// still ghosted until its release. This cancels any elimination phase, so it happens once.
void Arena::relocate(unsigned racer, course::Driver& driver, Vec3 near) {
    auto& kart = karts[racer];
    course::Position3 marker{}, rotation{};
    std::optional<unsigned> enemyPoint;
    if (map.respawns.empty()) {
        const auto& start = arenaStart(map, setup.spawns[racer]);
        marker = point(start.position), rotation = point(start.rotation);
    } else {
        const auto nearest = std::min_element(map.respawns.begin(), map.respawns.end(), [&](const auto& a, const auto& b) {
            return planar(a.position, near) < planar(b.position, near);
        });
        marker = point(nearest->position), rotation = point(nearest->rotation);
        // The marker names the enemy point a CPU resumes from (CpuField::respawn).
        if (nearest->enemyPoint < map.enemyPoints.size()) enemyPoint = nearest->enemyPoint;
    }
    const auto position = course::respawnPosition(marker, rotation, racer, true);
    // The outstanding elimination, not the balloon count: after the stage closes the revive
    // cannot restore balloons, and a later fall must not revive the kart again.
    const bool revive = kart.out != Out::none;
    driver.relocate(position, rotation[1], revive ? reviveLowering : course::Driver::Lowering{});
    kart.moved = true;
    kart.walker = {.point = enemyPoint.value_or(nearestPoint(vector(position)))};
    if (!revive) return;
    kart.out = Out::none;
    kart.counter = 0;
    kart.reviving = true;
    scores.revive(racer);
    ++kart.stats.revives;
}

void Arena::eliminate(unsigned racer) {
    auto& kart = karts.at(racer);
    if (kart.out != Out::none) return;
    kart.out = Out::waiting;
    kart.counter = 0;
    kart.reviving = false;
    ++kart.stats.eliminations;
}

void Arena::handle(unsigned racer, const Change& change) {
    if (change.eliminated) eliminate(racer);
    if (change.dropped) dropCoins(positions[racer], change.dropped);
}

// 0x80581824: the wait counts only while the kart is not being rescued; a fall pauses it and its
// relocation revives the kart instead. The vanish then runs to its end without physics.
void Arena::updateElimination(unsigned racer, course::Driver& driver) {
    auto& kart = karts[racer];
    switch (kart.out) {
        case Out::none: return;
        case Out::waiting:
            if (driver.rescue() != course::Driver::Rescue::none || driver.inCannon()) return;
            if (++kart.counter == eliminationWait) kart.out = Out::vanishing, kart.counter = 0;
            return;
        case Out::vanishing:
            ++kart.counter;
            if (kart.counter == vanishShrinkUpdates) driver.freeze();
            if (kart.counter == vanishUpdates) kart.out = Out::pending;
            return;
        case Out::pending: relocate(racer, driver, positions[racer]); return;
    }
}

float Arena::scale(unsigned racer) const {
    const auto& kart = karts.at(racer);
    if (kart.out == Out::pending) return 0;
    if (kart.out != Out::vanishing) return 1;
    return std::max(0.f, 1 - vanishShrink * float(std::min(kart.counter, vanishShrinkUpdates)));
}

void Arena::begin(std::span<course::Driver* const> drivers, std::span<course::DriverInput> inputs, unsigned humans) {
    if (drivers.size() != karts.size() || inputs.size() < karts.size()) throw std::invalid_argument("One kart per entrant");
    timer.update = next++;
    // The stage ends before this update's hooks run, so nothing scores from then on.
    const unsigned since = timer.update >= scores.rules().endDelay ? timer.update - scores.rules().endDelay : 0;
    if (!ended && Clock{timer.limitMs, since}.expired()) {
        ended = true;
        scores.close();
    }
    using Rescue = course::Driver::Rescue;
    for (unsigned i = 0; i < karts.size(); ++i) {
        auto& kart = karts[i];
        auto& driver = *drivers[i];
        kart.moved = kart.forced = false;
        kart.before = driver.rescue();
        // A fall counts down before the AI update, which may start a forced rescue of its own.
        const bool due = driver.fallExpired();
        const bool frozen = driver.isFrozen() || kart.out == Out::pending;
        if (!(humans >> i & 1) && !frozen) inputs[i] = steer(i, driver);
        if (due) relocate(i, driver, kart.fallFrom);
        else updateElimination(i, driver);
        driver.setGhost(ghosted(i));
        if (kart.before != Rescue::falling && driver.rescue() == Rescue::falling && !kart.forced)
            kart.fallFrom = vector(driver.state().position);
    }
}

void Arena::moved(std::span<course::Driver* const> drivers) {
    using Rescue = course::Driver::Rescue;
    for (unsigned i = 0; i < karts.size(); ++i) {
        auto& kart = karts[i];
        auto& driver = *drivers[i];
        positions[i] = vector(driver.state().position);
        const auto now = driver.rescue();
        if (now == Rescue::falling && kart.before != Rescue::falling) {
            if (!kart.forced) {
                // A fall boundary, or below y = 0: the loss without an attacker (0x80538BC0).
                kart.fallFrom = positions[i];
                ++kart.stats.falls;
                handle(i, scores.lose(i));
            }
        }
        if (kart.reviving && now != Rescue::lowering) {
            kart.reviving = false;
            driver.setGhost(ghosted(i));
        }
    }
    if (scores.rules().game == Game::coin) collectCoins(drivers);
}

void Arena::applyHits(std::span<const Hit> hits) {
    for (const auto& hit : hits) handle(hit.victim, scores.apply(hit));
}

// Inferred from the coin manager fields: start coins at GO, and once no more than refill remain
// on the field, batch more while the field and the held coins stay within the pool.
void Arena::spawnCoins(unsigned wanted) {
    std::vector<unsigned> free;
    for (unsigned i = 0; i < field.size(); ++i)
        if (field[i].placement >= 0 && !field[i].present) free.push_back(i);
    wanted = std::min<unsigned>(wanted, unsigned(free.size()));
    for (unsigned k = 0; k < wanted; ++k) {
        std::swap(free[k], free[k + stream.below(unsigned(free.size()) - k)]);
        field[free[k]].present = true;
    }
}

void Arena::dropCoins(Vec3 at, unsigned count) {
    for (unsigned k = 0; k < count; ++k) {
        const float angle = 2 * std::numbers::pi_v<float> * float(k) / float(count);
        field.push_back({at + Vec3{std::cos(angle), 0, std::sin(angle)} * dropRadius, -1, true, dropGrace});
    }
}

// Once the round stops scoring, the coins on the field stay where they are.
void Arena::collectCoins(std::span<course::Driver* const> drivers) {
    if (!scores.scoring()) return;
    for (auto& coin : field) {
        if (!coin.present) continue;
        if (coin.grace) {
            --coin.grace;
            continue;
        }
        for (unsigned i = 0; i < karts.size(); ++i) {
            const auto rescue = drivers[i]->rescue();
            if (rescue == course::Driver::Rescue::falling || rescue == course::Driver::Rescue::lowering) continue;
            if (length(positions[i] - coin.position) > coinReach) continue;
            coin.present = false;
            scores.collect(i);
            ++karts[i].stats.pickups;
            break;
        }
    }
    std::erase_if(field, [](const Coin& coin) { return coin.placement < 0 && !coin.present; });
    unsigned present = 0, held = 0;
    for (const auto& coin : field) present += coin.present;
    for (unsigned i = 0; i < scores.size(); ++i) held += scores.at(i).coins;
    const auto& rules = scores.rules().coins;
    if (present <= rules.refill && present + held < rules.pool)
        spawnCoins(std::min(rules.batch, rules.pool - present - held));
}

std::vector<CoinView> Arena::coins() const {
    std::vector<CoinView> result;
    for (const auto& coin : field)
        if (coin.present) result.push_back({coin.position, coin.placement < 0});
    return result;
}

}  // namespace native::battle
