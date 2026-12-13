#include <cstdio>
#include <cstdlib>
#include <source_location>

#include "race.hpp"

using namespace port::race;

static unsigned checks;
static void check(bool value, std::source_location here = std::source_location::current()) {
    if (!value) {
        std::fprintf(stderr, "Race check failed at line %u\n", here.line());
        std::exit(1);
    }
    ++checks;
}

int main() {
    const auto unused = []() -> unsigned { std::abort(); };
    for (unsigned value = 0; value <= 255; ++value) {
        auto laps = [=] { return static_cast<std::uint8_t>(value); };
        check(lapCount(Edition::Pal, true, laps) == (value > 0 && value <= 9 ? value : 3));
        check(lapCount(Edition::Retro, false, laps) == (value > 0 && value <= 13 ? value : 3));
        check(hudPlayerId(laps()) == (value < 128 ? int(value) : int(value) - 256));
    }
    check(lapCount(Edition::Pal, false, unused) == 3);
    check(!nextCourse(Edition::Pal, 1, unused));
    check(!nextCourse(Edition::Retro, 0, [] { return 3u; }));
    auto pal = nextCourse(Edition::Pal, 0, [] { return 1u; });
    auto retroCourse = nextCourse(Edition::Retro, 0, [] { return 1u; });
    check(pal && pal->courseId([](unsigned race) { return 100 + race; }) == 102);
    check(retroCourse && retroCourse->courseId([](unsigned) -> unsigned { std::abort(); }) == 0);
    check(countdown(0, [] { return 239u; }) == 1);
    check(countdown(0, [] { return 241u; }) == 0xffffffffu);
    check(countdown(11, unused) == 0 && countdown(12, unused) == 0);
    const auto ghost = [](int) { return PlayerType::Ghost; };
    check(isLiveView(4, [] { return -1; }, ghost));
    check(!isLiveView(0, [] { return 0; }, ghost));
    check(isTimeAttackReplay(2, [] { return PlayerType::Ghost; }));
    check(!isTimeAttackReplay(5, [] { return std::optional<PlayerType>{}; }));
    const auto typeAt = [](unsigned index) { return index == 1 ? PlayerType::Ghost : PlayerType::Local; };
    const auto flagsAt = [](unsigned index) {
        check(index != 1);
        return index == 2 ? 0 : 2;
    };
    unsigned index = 99;
    check(!canEndTimeAttack(false, unused, unused, typeAt, flagsAt, index) && index == 99);
    check(canEndTimeAttack(true, [] { return true; }, [] { return 2u; }, typeAt, flagsAt, index) && index == 2);
    check(!canEndTimeAttack(true, [] { return true; }, [] { return 3u; }, typeAt, flagsAt, index) && index == 2);
    constexpr RaceTime start{1, 59, 980}, end{2, 0, 5}, invalid{0, 0, 0, 0};
    check(lapSplit(start, end, false) == RaceTime{0, 0, 25});
    check(lapSplit(end, start, false) == RaceTime{});
    check(lapSplit(std::nullopt, invalid, true) == invalid);
    check(lapSplit(start, invalid, false) == RaceTime{0xffff, 0, 0});
    check(lapSplit(start, end, true) == maximumTime);
    check(elapsedTime(invalid, true) == RaceTime{0xffff, 0, 0, 0});
    check(elapsedTime(std::nullopt, false) == RaceTime{});
    using retro::Selection;
    const auto hud = [](unsigned slot) -> std::optional<std::uint8_t> {
        check(slot < 2);
        if (slot == 1) return std::nullopt;
        return 231;
    };
    check(retro::resolveHudPlayer(-1, std::nullopt, hud) == -1);
    check(retro::resolveHudPlayer(-1, Selection{0, 2}, hud) == 231);
    check(retro::resolveHudPlayer(-1, Selection{1, 2}, hud) == 0);
    check(retro::resolveHudPlayer(-1, Selection{2, 2}, hud) == 0);
    check(retro::raceUpdateResult(7, -1) == 1 && retro::raceUpdateResult(6, -1) == -1);
    check(retro::checkpointTarget(42, 55, std::nullopt) == 55);
    check(retro::checkpointTarget(42, 55, 1) == 55);
    check(retro::checkpointTarget(42, 55, 2) == 42);
    std::printf("Race: %u standalone checks passed\n", checks);
}
