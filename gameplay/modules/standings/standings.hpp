#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <utility>

namespace port::standings {

using std::int16_t;
using std::int32_t;
using std::uint8_t;
using std::uint16_t;
using std::uint32_t;

struct CheckPath {
    uint8_t start;
    uint8_t length;

    constexpr uint8_t last() const { return static_cast<uint8_t>(start + length - 1); }
};

// Endpoints are byte-sized. A path ending past 255 is not a circular range.
constexpr std::optional<uint32_t> findPath(int32_t checkpoint, uint32_t count, auto start, auto length) {
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t first = start(i);
        if (checkpoint < first) continue;
        if (checkpoint <= CheckPath{first, length(i)}.last()) return i;
    }
    return std::nullopt;
}

constexpr auto findPath(int32_t checkpoint, std::span<const CheckPath> paths) {
    return findPath(checkpoint, static_cast<uint32_t>(paths.size()),
                    [&](auto i) { return paths[i].start; }, [&](auto i) { return paths[i].length; });
}

struct RatingChange {
    uint32_t points;
    constexpr uint16_t capped() const { return static_cast<uint16_t>(std::min(points, 9999u)); }
};

constexpr RatingChange changeRating(uint16_t current, int32_t delta) {
    const auto sum = static_cast<int32_t>(current + static_cast<uint32_t>(delta));
    return {static_cast<uint32_t>(std::max(1, sum))};
}

struct CupRank {
    uint32_t base;
    uint32_t penalty;

    constexpr uint32_t grade() const { return std::min(base + penalty, 7u); }
};

constexpr CupRank rankCup(int16_t performance, auto performanceCutoff, auto totalPoints, auto pointsCutoff) {
    uint32_t base = 0;
    while (base < 5 && performance < performanceCutoff(base)) ++base;
    const uint16_t points = totalPoints();
    uint32_t penalty = 0;
    while (penalty < 4 && points < pointsCutoff(penalty)) ++penalty;
    return {base, penalty};
}

struct CupRules {
    std::array<int32_t, 5> performanceCutoffs;
    std::array<uint16_t, 4> pointsCutoffs;

    constexpr CupRank rank(int16_t performance, uint16_t points) const {
        return rankCup(performance, [&](auto i) { return performanceCutoffs[i]; },
                       [=] { return points; }, [&](auto i) { return pointsCutoffs[i]; });
    }
};

enum class Team : uint8_t { first, second };

struct TeamScore {
    Team team;
    uint16_t points;
};

struct TeamTotals {
    uint16_t first = 0;
    uint16_t second = 0;

    // Each team has its own 16-bit accumulator. Ties favor the first team.
    static constexpr uint16_t add(uint16_t total, uint16_t points) {
        return static_cast<uint16_t>(total + points);
    }

    constexpr Team winner() const { return second > first ? Team::second : Team::first; }
};

constexpr uint32_t accumulateTeams(auto playerCount, auto readScore, auto total, auto save) {
    uint32_t index = 0;
    while (index < playerCount()) {
        const auto [team, points] = readScore(index++);
        save(team, TeamTotals::add(total(team), points));
    }
    return index;
}

constexpr TeamTotals tally(std::span<const TeamScore> scores) {
    TeamTotals totals;
    const auto value = [&](Team team) -> uint16_t& {
        return team == Team::first ? totals.first : totals.second;
    };
    accumulateTeams([&] { return scores.size(); }, [&](auto i) { return scores[i]; }, value,
                    [&](Team team, uint16_t points) { value(team) = points; });
    return totals;
}

struct Result {
    uint16_t points;
    uint8_t position;
};

struct Cup {
    uint8_t round = 0;
    uint8_t laps = 3;
    uint32_t flags = 0;
    std::array<Result, 12> results{};

    explicit constexpr Cup(uint32_t previousFlags = 0) : flags(previousFlags & ~7u) {
        for (uint8_t i = 0; i < results.size(); ++i) results[i].position = i + 1;
    }

    constexpr void advance(std::span<const Result, 12> standings) {
        round = round < 100 ? round + 1 : 0;
        std::copy(standings.begin(), standings.end(), results.begin());
    }
};

namespace retro {

constexpr uint32_t boundIndex(uint32_t index, uint32_t count) {
    return index < count ? index : static_cast<uint16_t>(count - 1);
}

struct Interval {
    uint32_t start;
    uint32_t end;

    constexpr bool wraps() const { return start > end; }
    constexpr bool contains(uint32_t value) const {
        if (wraps()) return value >= start || value <= end;
        return value >= start && value <= end;
    }
    constexpr Interval bounded(uint32_t count) const {
        return {boundIndex(start, count), boundIndex(end, count)};
    }
    constexpr bool contains(uint32_t value, uint32_t count) const {
        return count && bounded(count).contains(boundIndex(value, count));
    }
};

struct Lap {
    uint32_t index;
    constexpr uint32_t displayIndex() const { return std::min(index, 7u); }
};

constexpr Lap lapNumber(uint16_t lap, int32_t cycle) {
    const int32_t index = lap ? lap - 1 : 0;
    return {static_cast<uint32_t>(cycle ? index % cycle : std::min(index, 7))};
}

constexpr uint32_t checkpointOctant(uint16_t checkpoint, uint32_t count) {
    return count ? boundIndex(checkpoint, count) * 8u / count : 0;
}

struct Progress {
    uint32_t hundredths;
    constexpr uint32_t display() const { return std::min(hundredths, 799u); }
};

constexpr Progress packProgress(Lap lap, uint32_t percent) {
    return {lap.displayIndex() * 100 + std::min(percent, 100u)};
}

struct Distance {
    double clamped;
    double offset;
    double scaled;
};

// Clamp the upper end only on non-repeating courses.
constexpr Distance measure(double position, double lower, std::optional<double> upper,
                           double origin, double scale) {
    if (position < lower) position = lower;
    if (upper && position > *upper) position = *upper;
    const double offset = static_cast<float>(position - origin);
    return {position, offset, static_cast<float>(scale * offset)};
}

struct CycleProgress {
    uint32_t period;
    uint32_t completed;
    Progress withinCycle;
};

constexpr CycleProgress splitProgress(int32_t raw, uint32_t lapsPerCycle) {
    const auto distance = static_cast<uint32_t>(std::max(raw, 0));
    const auto period = lapsPerCycle * 100u;
    const auto within = static_cast<int32_t>(period) > 0 ? distance % period : distance;
    return {period, distance - within, {within}};
}

constexpr Progress progress(float position, uint32_t lapsPerCycle = 0) {
    const auto upper = lapsPerCycle ? std::nullopt : std::optional<double>{9};
    const double value = measure(position, 1, upper, 1, 100).scaled;
    if (!(value > 0)) return {0}; // Includes unordered values.
    constexpr auto limit = std::numeric_limits<int32_t>::max();
    return splitProgress(value >= limit ? limit : static_cast<int32_t>(value), lapsPerCycle).withinCycle;
}

constexpr bool eligible(uint32_t index, auto playerType, auto hasEntry) {
    if (index >= 12) return false;
    const auto type = playerType(index);
    return (type == 0 || type == 3) && hasEntry(index);
}

struct ActivePlayers {
    static constexpr uint8_t unassigned = 0xff;
    static constexpr uint32_t capacity = 8;
    std::array<uint8_t, capacity> saved{};
    uint8_t active = unassigned;
    uint32_t depth = 0;

    static constexpr uint8_t slot(uint32_t id) {
        return id < 12 ? static_cast<uint8_t>(id) : unassigned;
    }

    // Retain the nesting depth even when the stack has no room to save another ID.
    constexpr void push(uint32_t id) {
        if (depth < capacity) saved[depth] = active;
        active = slot(id);
        ++depth;
    }
    constexpr void pop() {
        if (!depth) active = unassigned;
        else if (--depth < capacity) active = saved[depth];
    }
};

} // namespace retro
} // namespace port::standings
