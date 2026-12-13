#include "session.hpp"
#include <cstdio>
#include <cstdlib>
#include <initializer_list>

using namespace port::session;

static void require(bool condition, int line) {
    if (!condition) {
        std::fprintf(stderr, "Session check failed at line %d\n", line);
        std::exit(1);
    }
}
#define CHECK(condition) require(condition, __LINE__)

int main() {
    CHECK(advanceFrameBit(1u, 0xffffffffu) == 0x80000000u);
    CHECK(advanceFrameBit(0x80u, 0x20u) == 0x80000000u);
    CHECK(advanceFrameBit(0x80u, 0x40u) == 0x40u);
    CHECK(advanceFrameBit(0x7u, 0xfu) == 0x3u);
    for (auto edition : {Edition::pal, Edition::retro}) {
        State race;
        Input input{.edition = edition, .requestStart = true, .frameMask = 0xffffffffu};
        for (int i = 0; i < 50; ++i) {
            CHECK(!advance(race, input).startGhosts);
            CHECK(race.phase == Phase::waiting);
        }
        input.playersReady = true;
        CHECK(advance(race, input).startGhosts);
        CHECK(race.phase == Phase::countdown && race.waitingFrames == 51 && race.elapsed == 0);
        for (unsigned i = 1; i < 240; ++i) {
            const auto events = advance(race, input);
            CHECK(!events.startGhosts && !events.preloadRequested && !race.timerRunning);
            CHECK(race.phase == Phase::countdown && race.elapsed == i);
            CHECK(race.frameBit == (0x80000000u >> ((i - 1) % 32)));
        }
        CHECK(advance(race, input).preloadRequested);
        CHECK(race.timerRunning && race.phase == Phase::running && race.elapsed == 240);
        for (unsigned i = 0; i < 300; ++i) CHECK(!advance(race, input).preloadRequested);
        race.phase = Phase::finishing;
        CHECK(!advance(race, input).startGhosts && race.phase == Phase::finished);

        input.playersReady = false;
        input.retroSelectionOverride = true;
        race = {};
        CHECK(advance(race, input).startGhosts == (edition == Edition::retro));
        input.retroSelectionOverride = false;
        for (int mode : {6, 7, 10, 11, 12, 13}) {
            input.mode = mode;
            race = {};
            auto events = advance(race, input);
            CHECK(events.startGhosts == (edition == Edition::retro && mode >= 7));
            CHECK(events.resetActivity == (events.startGhosts && mode >= 7 && mode <= 10));
            race.phase = Phase::countdown;
            CHECK(advance(race, input).preloadRequested == (mode == 11 || mode == 12));
        }

        for (int camera : {1, 2, 3, 4, 5}) {
            input = {.edition = edition, .mode = 8, .camera = camera, .forceThrough = 2};
            race = {.forced = true};
            auto events = advance(race, input);
            CHECK(events.startGhosts && events.resetActivity && race.monitorActivity);
            CHECK(events.preloadRequested == (camera >= 2 && camera <= 4));
            CHECK(race.forced && race.elapsed == 0);
            for (int i = 1; i <= 3; ++i) {
                CHECK(!advance(race, input).startGhosts);
                CHECK(race.forced == (i <= 2));
            }
        }
        input = {.edition = edition, .camera = 5, .demoActive = true, .confirmPressed = true};
        race = {};
        for (unsigned i = 0; i < 60; ++i) {
            CHECK(!advance(race, input).restartSection);
            CHECK(!race.exitRequested);
        }
        CHECK(!advance(race, input).restartSection && race.exitRequested);
        CHECK(advance(race, input).restartSection);
        race.waitingFrames = 0xffff;
        input.demoActive = false;
        CHECK(!advance(race, input).restartSection && race.waitingFrames == 0);
    }
    std::puts("Session transitions passed for PAL and Retro Rewind");
}
