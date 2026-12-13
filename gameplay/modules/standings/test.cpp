#include "standings.hpp"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace {
using namespace port::standings;

unsigned checks = 0;

void check(bool result, int line) {
    if (!result) {
        std::fprintf(stderr, "Standing rule failed at line %d\n", line);
        std::exit(1);
    }
    ++checks;
}
#define CHECK(...) check((__VA_ARGS__), __LINE__)

void testCheckpoints() {
    constexpr std::array<CheckPath, 4> paths{{{3, 4}, {6, 4}, {50, 0}, {250, 10}}};
    CHECK(findPath(6, paths) == 0);
    CHECK(findPath(7, paths) == 1);
    for (auto id : {-1, 0, 2, 10, 49, 50, 250, 255, 256}) CHECK(!findPath(id, paths));
    CHECK(findPath(255, std::array{CheckPath{0, 0}}) == 0);
    unsigned reads = 0;
    CHECK(!findPath(2, 4, [&](auto i) { return paths[i].start; },
                    [&](auto i) { ++reads; return paths[i].length; }));
    CHECK(reads == 0);
}

void testCup() {
    constexpr CupRules rules{{200, 100, 0, -100, -200}, {60, 55, 50, 45}};
    CHECK(rules.rank(200, 60).grade() == 0);
    CHECK(rules.rank(199, 59).grade() == 2);
    CHECK(rules.rank(-100, 45).grade() == 6);
    CHECK(rules.rank(-201, 44).grade() == 7);
    CHECK(changeRating(3, -4).capped() == 1);
    CHECK(changeRating(9999, 1).capped() == 9999);
    CHECK(changeRating(149, -33).capped() == 116);
    CHECK(changeRating(1, std::numeric_limits<int32_t>::max()).capped() == 1);

    Cup cup(0x57);
    CHECK(cup.round == 0 && cup.laps == 3 && cup.flags == 0x50);
    auto results = cup.results;
    for (unsigned i = 0; i < results.size(); ++i) {
        CHECK(results[i].points == 0 && results[i].position == i + 1);
        results[i].points = 15 - i;
        results[i].position = 12 - i;
    }
    for (int i = 1; i <= 100; ++i) {
        cup.advance(results);
        CHECK(cup.round == i);
        CHECK(cup.results[0].points == 15 && cup.results[11].position == 1);
    }
    cup.advance(results);
    CHECK(cup.round == 0);

    std::array<TeamScore, 3> scores{{{Team::first, 3}, {Team::second, 9}, {Team::first, 6}}};
    CHECK(tally(scores).winner() == Team::first);
    scores[0].points = 65535;
    CHECK(tally(scores).winner() == Team::second && tally(scores).first == 5);
}

void testPlayerSelection() {
    using namespace port::standings::retro;
    ActivePlayers players;
    for (unsigned i = 0; i < 10; ++i) players.push(i);
    CHECK(players.depth == 10 && players.active == 9);
    players.pop();
    players.pop();
    CHECK(players.depth == 8 && players.active == 9);
    players.pop();
    CHECK(players.active == 6);
    for (int i = 0; i < 8; ++i) players.pop();
    CHECK(players.depth == 0 && players.active == ActivePlayers::unassigned);
    players.push(12);
    CHECK(players.active == ActivePlayers::unassigned);

    unsigned typeReads = 0, entryReads = 0;
    const auto type = [&](auto i) { ++typeReads; return i; };
    const auto entry = [&](auto i) { ++entryReads; return i == 3; };
    CHECK(!eligible(12, type, entry));
    CHECK(typeReads == 0);
    CHECK(!eligible(1, type, entry));
    CHECK(entryReads == 0);
    CHECK(eligible(3, type, entry));
    CHECK(!eligible(0, type, entry));
}

void testProgress() {
    using namespace port::standings::retro;
    CHECK(Interval{7, 2}.contains(0));
    CHECK(!Interval{7, 2}.contains(4));
    CHECK(Interval{7, 2}.contains(400, 8));
    CHECK(!Interval{0, 0}.contains(0, 0));
    CHECK(lapNumber(0, 0).displayIndex() == 0);
    CHECK(lapNumber(9, 3).displayIndex() == 2);
    CHECK(lapNumber(255, 0).displayIndex() == 7);
    CHECK(checkpointOctant(4, 0) == 0);
    CHECK(checkpointOctant(8, 8) == 7);
    for (unsigned i = 0; i < 128; ++i) CHECK(checkpointOctant(i, 128) == i / 16);
    CHECK(packProgress({8}, 250).display() == 799);
    CHECK(progress(-100).display() == 0);
    CHECK(progress(1.5f).display() == 50);
    CHECK(progress(4.5f, 3).display() == 50);
    CHECK(progress(9).display() == 799);
    CHECK(progress(std::numeric_limits<float>::infinity()).display() == 799);
    CHECK(progress(std::numeric_limits<float>::quiet_NaN()).display() == 0);
    for (unsigned lap = 1; lap <= 16; ++lap) {
        for (unsigned eighth = 0; eighth < 8; ++eighth) {
            const float position = lap + 0.125f * eighth;
            const auto packed = packProgress(lapNumber(lap, 3), eighth * 100 / 8);
            CHECK(progress(position, 3).display() == packed.display());
        }
    }
}
} // namespace

int main() {
    testCheckpoints();
    testCup();
    testPlayerSelection();
    testProgress();
    std::printf("Standings passed %u checks\n", checks);
}
