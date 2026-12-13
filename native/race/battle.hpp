#pragma once

// Offline Balloon Battle and Coin Runners: the rules in minigame.kmg, balloons, coins, scores,
// ranks and the round clock, and the arena side of a round: CPU steering over the arena route,
// falls, eliminations and revives, and coins on the field. The karts, their course physics and the
// item world belong to the race scene, which shares them with races. Addresses are PAL StaticR.
// Where the original was not ported instruction by instruction the comment says so.

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "course_assets.hpp"
#include "driver.hpp"
#include "rank_manager.hpp"
#include "route.hpp"

namespace native::battle {

using race::Vec3;
inline constexpr unsigned entrants = 12;

enum class Game : std::uint8_t { balloon, coin };
// Team::none plays every entrant for themselves (RaceConfig player +0xF4 value 2). The zero
// value is none, so a value-initialized setup is every entrant for themselves.
enum class Team : std::uint8_t { none, red, blue };
// Team play splits the field by registration order, the player leading red, as the VS series
// pages do (series::team). The original's assignment is not ported.
constexpr Team alternateTeam(unsigned racer) { return racer % 2 ? Team::blue : Team::red; }

// ---------------------------------------------------------------- rules

// RKMG +0x1C8 to +0x1D2, read by the balloon hooks (0x80538770 to 0x80538CE0). An opponent's pop
// adds pop to the attacker and popped to the victim. When it takes the last balloon they also
// add lastPop and eliminated. A teammate's pop adds teamPop and teamPopped instead. A loss without
// an attacker adds popped, and eliminated with the last balloon. Scores stop at zero.
struct ScoreDeltas {
    int pop{}, lastPop{}, eliminated{}, popped{}, teamPop{}, teamPopped{};
};

// Coin Runners, from the coin manager setup (0x8087B4D0). The first four depend on course and
// player count. An item hit or a fall drops hitPercent of the victim's coins rounded up, at least
// hitMinimum (0x80539A90). A steal moves steal coins between opponents (0x80539B30).
struct CoinRules {
    unsigned pool{}, start{}, batch{}, refill{};  // RKMG +1136, +916, +1356 and +1576 tables
    unsigned hitPercent{}, hitMinimum{}, steal{};
};

struct Rules {
    Game game{};
    unsigned players{entrants};
    unsigned timeLimitMs{};  // RKMG +16 (balloon) or +476 (coin) table, in seconds
    ScoreDeltas score{};
    CoinRules coins{};
    // Updates after the timer limit before the round stops scoring: the balloon stage ends on the
    // limit update, the coin stage one update later (observed, PAL).
    // Retro Rewind's Coin Runners stage ended 46 updates after the limit in the observed run.
    unsigned endDelay{};
};

// courseId is the battle slot (32 to 41), players 2 to 12.
Rules readRules(std::span<const std::uint8_t> kmg, Game, unsigned courseId, unsigned players = entrants);
// Retro Rewind's Code.pul (0x803A12D0) renames the file by its battle settings: Rinigame.kmg for
// its own rules and Einigame.kmg for the elimination format. The disc reads minigame.kmg.
std::string_view rulesFile(bool retro, bool elimination = false);
// The rules file from the course's shared archives.
Rules loadRules(const course::CourseAssets&, Game, bool retro, bool elimination = false,
                unsigned players = entrants);

inline constexpr unsigned startBalloons = 3;      // 0x80538E00 revives with three
inline constexpr unsigned maxBalloons = 5;        // 0x8086A190: a steal past five only pops
// A kart without balloons (0x80581778, 0x80581824) is ghosted and waits eliminationWait updates,
// counting only while it is not being rescued. It then vanishes for vanishUpdates: it shrinks by
// vanishShrink each update for its first vanishShrinkUpdates (0x80596480), then holds without
// physics or contacts. The next update relocates it to a marker with three balloons (0x80538E00),
// still ghosted while it lowers by reviveLowering (0x80579A50) and from its release on driving
// again. The last pop at T relocates at T + 351 and releases at T + 491 (race.tsv, both editions).
inline constexpr unsigned eliminationWait = 150, vanishUpdates = 200, vanishShrinkUpdates = 20;
inline constexpr float vanishShrink = .05f;
inline constexpr course::Driver::Lowering reviveLowering{.step = .75f, .held = 140};

// ---------------------------------------------------------------- clock

// The round clock. Update 0 is GO (race timer 240). From update 1 the timer shows frame
// update - 1 in the race timer's single-precision milliseconds, so a 3:00 limit is first
// reached on update 10791.
struct Clock {
    unsigned limitMs{};
    unsigned update{};

    unsigned elapsedMs() const;
    unsigned remainingMs() const { return limitMs - std::min(limitMs, elapsedMs()); }
    bool expired() const { return elapsedMs() >= limitMs; }
};

// ---------------------------------------------------------------- scoring

struct Entrant {
    Team team{Team::none};
    int score{};  // Coin Runners: the coins held
    unsigned balloons{};
    unsigned coins{};
    unsigned rank{};  // one-based
};

// What one scoring hook did, for the arena that owns the karts and coins.
struct Change {
    bool popped{};        // a balloon left the victim
    bool eliminated{};    // the victim lost its last balloon
    unsigned dropped{};   // coins the victim dropped onto the field
    unsigned moved{};     // coins or balloons that went to the thief
};

// One damage entry shaped like race::ItemHit (owner, victim, KartAction id or -1, event). A star,
// bullet or mega ram (actions 3, 6 and 13) steals. Any other started action is a pop, or a loss
// when the owner is the victim. Entries without an action (ink, a rejected hit) and cloud passes
// score nothing. A thunder cloud's strike scores only in Coin Runners, credited to the racer who
// last passed the cloud (0x807AF76C).
enum class Event : std::uint8_t { hit, cloudPass, cloudStrike };
struct Hit {
    unsigned owner{}, victim{};
    int action{-1};
    Event event{Event::hit};
};
enum class HitKind { none, pop, steal, loss };
HitKind classify(Hit, Game);

struct RoundResult {
    bool teams{};
    std::array<int, entrants> points{};
    std::array<int, 2> teamPoints{};  // red, blue
    int winner{-1};  // red 0 or blue 1 with teams, else the entrant; -1 on a tie
};

class Score {
public:
    // teams has one entry per player, all Team::none for individuals.
    Score(const Rules&, std::span<const Team> teams);

    // The gamemode hooks. All do nothing once the round has stopped scoring.
    Change pop(unsigned attacker, unsigned victim);  // an opponent's item hit
    Change steal(unsigned victim, unsigned thief);   // a ram or boost bump
    Change lose(unsigned racer);                     // a real fall or own item
    Change apply(Hit);
    void revive(unsigned racer);                     // balloons back to three
    void collect(unsigned racer, unsigned coins = 1);
    void close() { closed = true; }

    // Ranks sort by score, ties keeping the previous order (race.tsv, PAL first pop and steal).
    void rerank();
    // The item table row (1 to 3) of a box draw, 0x807BD374: how far the racer trails the best
    // opponent, teammates left out. Balloon Battle compares scores against 1 and 3, 4 or 5 by
    // player count, Coin Runners the coins held against 3 and 7.
    unsigned itemRow(unsigned racer) const;
    RoundResult result() const;

    const Rules& rules() const { return rule; }
    const Entrant& at(unsigned racer) const { return field.at(racer); }
    unsigned size() const { return unsigned(field.size()); }
    bool teams() const { return field.front().team != Team::none; }
    bool scoring() const { return !closed; }

private:
    bool sameTeam(unsigned a, unsigned b) const;
    unsigned coinLoss(unsigned victim) const;
    void add(unsigned racer, int delta);
    Change takeBalloon(unsigned victim);
    unsigned dropCoins(unsigned victim, unsigned count);

    Rules rule;
    std::vector<Entrant> field;
    std::vector<unsigned> order;  // racers by rank
    bool closed{};
};

// ---------------------------------------------------------------- arena

// The numbered start (KTPT player) of each entrant. Arenas keep twelve numbered points, and a
// leading -1 point (Retro wRR) is not one of them.
const race::StartPoint& arenaStart(const race::CourseRoute&, unsigned number);
// A random spawn order, separate from Grand Prix rankings. The original's draw is not ported.
std::array<unsigned, entrants> shuffledSpawns(race::cpu::Random&);

struct Setup {
    Game game{};
    std::array<Team, entrants> teams{};       // Team::none for individuals
    std::array<unsigned, entrants> spawns{};  // KTPT number per entrant
    std::uint64_t seed{1};                    // arena CPUs, coin placement and item draws
};

struct CoinView {
    Vec3 position;
    bool dropped{};
};

// Where an eliminated kart is (0x80581778 onward).
enum class Out : std::uint8_t { none, waiting, vanishing, pending };

// The arena side of a round over the scene's karts, which share one course. Each racing update
// (GO first) runs begin, the scene's kart update, moved, the item world's step, applyHits for
// that step's hits, then rerank, so views read ranks after every change of the update.
class Arena {
public:
    // objFlow is the course's ObjFlow.bin (the coin's sphere). The route must outlive the arena.
    Arena(const race::CourseRoute&, std::span<const std::uint8_t> objFlow, const Rules&, const Setup&);
    Arena(const Arena&) = delete;
    Arena& operator=(const Arena&) = delete;

    // Before the kart update: the clock, the stage end, falls that expired, the elimination
    // phases, and arena route steering for each kart without a human control (humans bit mask).
    // drivers and inputs are in entrant order; CPU entries of inputs are filled here.
    void begin(std::span<course::Driver* const> drivers, std::span<course::DriverInput> inputs, unsigned humans);
    // After the kart update: real falls lose (0x80538BC0), revived karts that were released
    // drive again, and coins are picked up.
    void moved(std::span<course::Driver* const> drivers);
    // The item world's hits of this update.
    void applyHits(std::span<const Hit>);
    template <class ItemHits>
    void applyItemHits(const ItemHits& hits) {
        std::vector<Hit> entries;
        for (const auto& hit : hits) entries.push_back({hit.owner, hit.victim, hit.action, Event(hit.event)});
        applyHits(entries);
    }
    // A boost bump without an item that takes a balloon or coins (the steal hook).
    void steal(unsigned victim, unsigned thief) { handle(victim, scores.steal(victim, thief)); }
    // Ranks after every change of the update.
    void rerank() { scores.rerank(); }

    const Score& score() const { return scores; }
    const Clock& clock() const { return timer; }
    // The stage has ended (balloon on the limit update, coin one or 46 later).
    bool finished() const { return ended; }
    // The kart was moved to a marker in the latest update.
    bool relocated(unsigned racer) const { return karts.at(racer).moved; }
    // The round's random stream, shared by the arena CPUs, coins and item draws.
    race::cpu::Random& random() { return stream; }
    std::vector<CoinView> coins() const;

    struct Stats {
        unsigned falls{}, rescues{}, eliminations{}, revives{}, advances{}, retargets{}, pickups{};
    };
    const Stats& stats(unsigned racer) const { return karts.at(racer).stats; }
    Out out(unsigned racer) const { return karts.at(racer).out; }
    // Eliminated or reviving: drawn without balloons until revived, passes through karts, takes no
    // boxes, coins or hits and holds no thunder cloud.
    bool ghosted(unsigned racer) const { return karts.at(racer).out != Out::none || karts.at(racer).reviving; }
    // The vanishing kart's size, 1 otherwise.
    float scale(unsigned racer) const;

private:
    struct Walker {
        unsigned point{};
        unsigned previous{~0u};
        unsigned sinceAdvance{}, slow{};
    };
    struct Kart {
        Walker walker{};
        course::Driver::Rescue before{};  // the rescue state when the update began
        Vec3 fallFrom{};
        Out out{Out::none};
        unsigned counter{};  // updates of the current elimination phase
        bool forced{};       // this update's fall was a forced rescue
        bool reviving{}, moved{};
        Stats stats{};
    };
    struct Coin {
        Vec3 position;
        int placement{-1};  // -1 for a dropped coin
        bool present{};
        unsigned grace{};
    };

    unsigned nearestPoint(Vec3) const;
    unsigned nextPoint(Walker&);
    course::DriverInput steer(unsigned racer, course::Driver&);
    void relocate(unsigned racer, course::Driver&, Vec3 near);
    void handle(unsigned racer, const Change&);
    void eliminate(unsigned racer);
    void updateElimination(unsigned racer, course::Driver&);
    void spawnCoins(unsigned count);
    void dropCoins(Vec3 at, unsigned count);
    void collectCoins(std::span<course::Driver* const>);

    const race::CourseRoute& map;
    Setup setup;
    Score scores;
    Clock timer;
    race::cpu::Random stream;
    std::vector<Kart> karts;
    std::vector<std::vector<unsigned>> neighbours;  // the arena route as an undirected point graph
    std::vector<Coin> field;
    std::array<Vec3, entrants> positions{};  // each kart after the latest kart update
    float coinReach{}, floorY{};
    unsigned next{};
    bool ended{};
};

}  // namespace native::battle
