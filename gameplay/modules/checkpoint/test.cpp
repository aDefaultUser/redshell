#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

#include "checkpoint.hpp"

using namespace port::checkpoint;

static unsigned checks;

static void check(bool condition) {
    if (!condition) {
        std::fprintf(stderr, "checkpoint check %u failed\n", checks + 1);
        std::exit(1);
    }
    ++checks;
}

int main() {
    constexpr Path path{0.25f, 0.5f, 1, 10};
    constexpr auto progress = path.progress(11, 0.5, 0.75f);
    static_assert(progress.pathStart == 0.25f && progress.checkpointStart == 0.375f);
    static_assert(progress.position == 0.4375f && progress.delta == 0.3125f);

    constexpr std::uint16_t branches[] = {3, 15, 0};
    constexpr Gate finish{0, 0, -1, {}};
    const Gate approach{10, 2, 7, branches};
    constexpr Path flat{1, 0, 0, 0};
    unsigned requests = 0;
    auto end = [&](State& p) {
        ++requests;
        ++p.lap;
        p.highestKey = 0;
    };
    State p{10, 1, 3, 2, 2, 0.5f, false};
    Crossing forward{p, approach, finish, 2};
    forward.update(flat, 0, false, end);
    check(requests == 1 && p.lap == 2 && p.currentKey == 0 && p.highestKey == 0);
    check(p.respawn == 3 && p.position == 0 && p.checkpoint == 0);

    Crossing reverse{p, finish, approach, 2};
    reverse.update(flat, 0, false, end);
    check(p.lap == 1 && p.highestKey == 2 && p.respawn == 7);
    p.finished = true;
    reverse.update(flat, 0, false, end);
    check(p.lap == 1);

    p.finished = false;
    p.highestKey = 1;
    p.position = 2;
    forward.update(flat, 0, false, end);
    check(requests == 1 && p.lap == 1);
    p.highestKey = 2;
    forward.from.next = {};
    p.position = 0.95f;
    forward.update(flat, 0, false, end);
    check(requests == 1);
    p.position = std::nextafter(0.95f, 1.0f);
    forward.update(flat, 0, false, end);
    check(requests == 2);

    reverse.to.next = {};
    reverse.retroReverseOverride = true;
    reverse.update(flat, 0, false, end);
    check(p.lap == 2);
    reverse.to.next = std::span(branches).first(1);
    reverse.update(flat, 0, false, end);
    check(p.lap == 1);
    reverse.retroReverseOverride = false;
    reverse.update(flat, 0, false, end);
    check(p.lap == 1);

    for (float distance : {0.6f, -0.6f, 0.0f, std::numeric_limits<float>::quiet_NaN()}) {
        p.position = distance;
        reverse.update(flat, 0, true, end);
        check(p.lap == 1 && requests == 2);
    }
    p.position = std::nextafter(-0.6f, -1.0f);
    reverse.update(flat, 0, true, end);
    check(p.lap == 0 && p.highestKey == 2);
    p.position = std::nextafter(0.6f, 1.0f);
    reverse.update(flat, 0, true, end);
    check(p.lap == 1 && requests == 3);
    std::printf("Checkpoint: %u checks passed\n", checks);
}
