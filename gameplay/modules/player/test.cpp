#include "player.hpp"

#include <bit>
#include <cstdio>
#include <cstdlib>
#include <limits>

using namespace port::player;

namespace {
unsigned checks = 0;
void check(bool ok, const char* name) {
    ++checks;
    if (ok) return;
    std::fprintf(stderr, "player check failed: %s\n", name);
    std::exit(1);
}

void race(Edition edition) {
    State p{};
    p.flags = tracking;
    Input in{};
    in.edition = edition;
    in.first = true;
    in.playerType = 4;
    in.mode = 7;
    in.found = 1;
    in.body = in.normalized = in.normal = {0, 1};
    in.afterTransition = {0.5f, 0.25f, 1};
    in.fraction = 0.5f;
    auto result = advance(p, in);
    check(result.searched && result.remoteSearch, "remote checkpoint search");
    check(result.transitioned && result.remoteTransition == (edition == Edition::pal), "edition transition");
    check(p.checkpoint == 1 && p.progress == 1.5f && p.best == p.progress, "new segment progress");

    in.first = false;
    in.fraction = 0.25f;
    in.normalized.z = -1;
    result = advance(p, in);
    check(!result.transitioned && result.testedHeading && (p.flags & wrongWay), "reverse on same segment");
    check(p.progress == 1.375f && p.best == 1.5f, "retain best progress when backtracking");

    in.normalized.z = 1;
    in.fraction = 3;
    in.lapLimit = 0.875f;
    result = advance(p, in);
    check(result.testedHeading && !(p.flags & wrongWay), "forward clears wrong way");
    check(p.progress == 1.875f && p.best == p.progress, "cap progress within lap");
    check(p.counters.elapsed == 3 && p.counters.leading == 1, "first-place duration");

    p.segment.length = -1;
    in.afterTransition = {1, 0, 2};
    in.fraction = 0;
    in.mode = 0;
    result = advance(p, in);
    check(result.transitioned && !result.remoteSearch && p.progress == 2, "reinitialize same checkpoint");
    in.found = -1;
    result = advance(p, in);
    check(result.searched && !result.projected && p.best == 2, "no checkpoint");
    p.flags |= finished;
    in.first = true;
    in.found = 1;
    in.fraction = 0.5f;
    advance(p, in);
    check(p.counters.elapsed == 5 && p.counters.leading == 1 && p.best == 2.5f, "freeze finished counters");
}

void gates() {
    State p{};
    Input in{};
    in.found = 0;
    in.normalized = in.body = {1, 0};
    in.normal = {0, 1};
    for (unsigned bits = 0; bits < 16; ++bits) {
        p.flags = bits & 1;
        in.hasCheckpoints = bits & 2;
        in.hasPaths = bits & 4;
        in.blocked = bits & 8;
        const auto result = advance(p, in);
        check(result.searched == (bits == 7), "search preconditions");
    }
    p.flags = tracking;
    in.blocked = false;
    for (int mode = -1; mode < 14; ++mode) {
        in.mode = mode;
        const bool shouldCheck = mode != 3 && mode != 9 && mode != 10;
        check(advance(p, in).testedHeading == shouldCheck, "heading mode");
    }
    check(p.flags & wrongWay, "threshold tie counts as reversed");
    in.stageEnabled = false;
    check(!advance(p, in).testedHeading, "disabled stage");
    in.stageEnabled = true;
    in.body = {0, -0.f};
    check(!advance(p, in).testedHeading, "zero body vector");
    p.counters = {0xffffffffu, 0xffffffffu};
    in.first = true;
    advance(p, in);
    check(!p.counters.elapsed && !p.counters.leading, "counter wrap");
}

void exceptionalInputs() {
    constexpr float nan = std::numeric_limits<float>::quiet_NaN();
    constexpr float infinity = std::numeric_limits<float>::infinity();
    check(heading({nan, 0}, {1, -infinity}).reversed(0), "unordered heading");
    const auto forwardNan = std::bit_cast<float>(0x7faf2cf4u);
    const auto facing = heading({1, forwardNan}, {1, nan});
    check(std::bit_cast<uint32_t>(facing.dot) == 0x7fef2cf4u, "heading quiets the forward payload");
    const auto negativeNan = std::bit_cast<float>(0xffc12345u);
    const auto result = project({negativeNan, nan, 1}, -infinity, 1, 1);
    check(std::bit_cast<uint32_t>(result.current()) == std::bit_cast<uint32_t>(nan), "offset NaN priority");
    check(!result.improves(0), "unordered distances never improve");
}
}
int main() {
    race(Edition::pal);
    race(Edition::retro);
    gates();
    exceptionalInputs();
    std::printf("%u standalone player checks passed\n", checks);
}
