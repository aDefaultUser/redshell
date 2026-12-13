#pragma once

#include <cstdint>
#include <optional>

namespace port::race {

enum class Edition { Pal, Retro };
enum class PlayerType : std::uint32_t { Local = 0, Ghost = 3 };

constexpr std::int32_t hudPlayerId(std::uint8_t id) { return static_cast<std::int8_t>(id); }

constexpr bool isLiveView(std::uint32_t camera, auto playerId, auto playerType) {
    if (camera >= 1 && camera <= 4) return true;
    const auto id = playerId();
    if (id < 0) return false;
    const auto type = playerType(id);
    return type != PlayerType::Local && type != PlayerType::Ghost;
}

constexpr bool isTimeAttackReplay(std::int32_t mode, auto firstPlayer) {
    return (mode == 2 || mode == 5) && firstPlayer() == PlayerType::Ghost;
}

struct Preload {
    Edition edition;
    std::uint8_t race;

    constexpr std::uint32_t courseId(auto courseAt) const { return edition == Edition::Retro ? 0 : courseAt(race); }
};

constexpr std::optional<Preload> nextCourse(Edition edition, std::int32_t mode, auto currentRace) {
    if (mode != 0) return std::nullopt;
    const auto index = currentRace();
    if (index >= 3) return std::nullopt;
    return Preload{edition, static_cast<std::uint8_t>(index + 1)};
}

constexpr std::uint8_t lapCount(Edition edition, bool custom, auto configuredLaps) {
    if (edition == Edition::Pal && !custom) return 3;
    const auto laps = configuredLaps();
    const std::uint8_t maximum = edition == Edition::Retro ? 13 : 9;
    return laps >= 1 && laps <= maximum ? laps : 3;
}

inline constexpr std::uint32_t countdownFrames = 240;

constexpr std::uint32_t countdown(std::int32_t mode, auto elapsedFrames) {
    if (mode == 11 || mode == 12) return 0;
    return countdownFrames - elapsedFrames();
}

// A missing course section prevents completion. Ghosts and computer players do not block it.
constexpr bool canEndTimeAttack(bool hasCheckpoints, auto hasPaths, auto playerCount, auto typeAt, auto flagsAt,
                                auto& index) {
    if (!hasCheckpoints || !hasPaths()) return false;
    const auto count = playerCount();
    for (index = 0; index < count; ++index) {
        if (typeAt(index) == PlayerType::Local && (flagsAt(index) & 2u) == 0) return false;
    }
    return true;
}

struct RaceTime {
    std::uint16_t minutes = 0;
    std::uint8_t seconds = 0;
    std::uint16_t milliseconds = 0;
    std::uint8_t valid = 1;
    constexpr bool operator==(const RaceTime&) const = default;
};

inline constexpr RaceTime maximumTime{99, 59, 999};

constexpr RaceTime elapsedTime(std::optional<RaceTime> timer, bool atLimit) {
    if (!timer) return {};
    return atLimit ? RaceTime{0xffff, 0, 0, timer->valid} : *timer;
}

// Keep the intermediate differences signed until narrowing the displayed fields.
struct Duration {
    int minutes;
    int seconds;
    int milliseconds;

    constexpr RaceTime display(bool valid) const {
        if (!valid) return {0xffff, 0, 0};
        return {static_cast<std::uint16_t>(minutes), static_cast<std::uint8_t>(seconds),
                static_cast<std::uint16_t>(milliseconds)};
    }
};

constexpr Duration difference(RaceTime previous, RaceTime current) {
    int ms = current.milliseconds - previous.milliseconds;
    int sec = current.seconds - previous.seconds - (ms < 0);
    int min = current.minutes - previous.minutes - (sec < 0);
    if (min < 0) return {};
    if (ms < 0) ms += 1000;
    if (sec < 0) sec += 60;
    return {min, sec, ms};
}

constexpr RaceTime lapSplit(std::optional<RaceTime> previous, RaceTime current, bool atLimit) {
    if (!previous) return current;
    if (atLimit) return maximumTime;
    return difference(*previous, current).display(previous->valid && current.valid);
}

namespace retro {

struct Selection {
    std::uint8_t slot;
    std::uint32_t count;
};

inline constexpr std::uint32_t hudOverrideFlag = 0x200;

constexpr std::int32_t resolveHudPlayer(std::int32_t original, std::optional<Selection> selection, auto hudAt) {
    if (!selection) return original;
    if (selection->slot >= selection->count) return 0;
    return hudAt(selection->slot).value_or(0);
}

constexpr std::int32_t raceUpdateResult(std::int32_t mode, std::int32_t original) { return mode >= 7 ? 1 : original; }

constexpr std::uint32_t checkpointTarget(std::uint32_t current, std::uint32_t expected,
                                         std::optional<std::uint8_t> activePlayerState) {
    return activePlayerState && *activePlayerState > 1 ? current : expected;
}
}  // namespace retro
}  // namespace port::race
