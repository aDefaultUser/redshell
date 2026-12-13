#include "ai.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numeric>

using namespace port::ai;

static void check(bool valid, const char* message) {
    if (!valid) {
        std::fprintf(stderr, "AI check failed: %s\n", message);
        std::exit(EXIT_FAILURE);
    }
}

static void testStandings() {
    struct Racer {
        uint32_t group;
        int32_t rank;
        int32_t target;
    };
    std::array<Racer, 4> race{{{2, 1, 0}, {1, 3, 0}, {2, -1, 0}, {2, 4, 0}}};
    auto size = [&] { return static_cast<int32_t>(race.size()); };
    auto write = [&](uint32_t index, int32_t target) { race.at(index).target = target; };
    auto rank = [&](uint32_t index) { return race.at(index).rank; };
    auto target = [&](uint32_t index) { return static_cast<uint32_t>(race.at(index).target); };
    auto inGroup = [&](uint32_t index) { return race.at(index).group == 2; };
    auto result = rankInStandingsOrder(size, 6, inGroup, write);
    check(result.visited == 4 && result.nextRank == 9, "only team members take ranks");
    check(target(0) == 6 && target(1) == 0 && target(2) == 7 && target(3) == 8, "team order");
    check(findTarget(size(), 7, target) == 2 && !findTarget(size(), 5, target), "rank lookup");
    check(assignTargets(size, 5, false, write) == 4 && findTarget(size(), 5, target) == 0, "tied targets");
    check(assignTargets(size, 1, true, write) == 4 && target(3) == 4, "consecutive targets");
    check(limitTargets(size, 2, rank, write) == 4 && target(0) == 2 && target(1) == 3 &&
              target(2) == 2 && target(3) == 4, "signed rank clamp");
    int32_t count = 4;
    check(assignTargets([&] { return count; }, 0, true, [&](uint32_t, uint32_t value) { count = value; }) == 1,
          "size change during assignment");
    check(gapToLeader(3.5, 2.25, 0).distance == 1.25f, "gap");
    check(gapToLeader(3, 4, 0).distance == 0, "negative gap");
    check(std::isnan(gapToLeader(3, NAN, 0).distance), "unordered gap");
}

static void testPermutations() {
    std::array<uint32_t, 8> order{};
    for (uint32_t size = 0; size <= order.size(); ++size) {
        std::iota(order.begin(), order.end(), 1u);
        uint32_t ordinal = 0;
        do {
            RankPermutation permutation(size, ordinal++);
            for (uint32_t position = 0; position < size; ++position) {
                check(!permutation.done() && permutation.next().index + 1 == order[position], "rank order");
            }
            check(permutation.done() && permutation.ordinal() == 0, "all ranks assigned");
        } while (std::next_permutation(order.begin(), order.begin() + size));
        check(ordinal == permutationCount(size), "number of permutations");
    }
    check(permutationCount(12) == 479001600, "full field");
    RankPermutation reverse(12, permutationCount(12) - 1);
    for (uint32_t i = 12; i; --i) check(reverse.next().index == i - 1, "reverse order");
}

static void testMotion() {
    check(teammates(2, 2) && !teammates(2, 3) && !teammates(-1, -1), "team membership");
    Airtime tracker{7, 0};
    int reads = 0;
    auto duration = [&] { ++reads; return 3u; };
    check(!tracker.startWindow(false, 3, duration) && !tracker.startWindow(true, 7, duration), "short airtime");
    check(tracker.startWindow(true, 6, duration) && reads == 1, "airtime threshold");
    for (uint32_t frames : {2u, 1u, 0u, 0u}) {
        tracker.advance(0);
        check(tracker.remaining == frames && tracker.previous == 0, "airtime decay");
    }
    auto blocked = [] { return true; };
    check(!canTrick(0, blocked).allowed && !canTrick(0x00800000, blocked).allowed, "trick lockout");
    check(canTrick(0x00800000, [] { return false; }).allowed, "trick eligibility");
    check(canTrick(0x40800000, blocked).blocker == 0x40000000, "trick flag priority");
    check(Difficulty{2, 1}.level(7) == 2 && Difficulty{2, 1}.level(1) == 1, "difficulty source");
    check(Difficulty{2, 1}.index() == 7 && Difficulty{3, 3}.index() == 0, "difficulty selection");
    check(addPathOffset(1, 2, 2).value == 2 && addPathOffset(1, -4, 2).value == -2, "path boundaries");
    check(addPathOffset(1, -0.25, 2).value == 0.75f && std::isnan(addPathOffset(1, NAN, 2).value), "path movement");
}

int main() {
    testStandings();
    testPermutations();
    testMotion();
    std::puts("AI rankings, permutations and motion passed");
}
