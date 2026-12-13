#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <span>

namespace port::collision {

inline constexpr std::uint32_t capacity = 256;
inline constexpr std::uint32_t disabled = 0x200;
enum class Group : std::uint32_t { player = 1, item = 2, object = 12, drivable = 16 };
inline constexpr std::array groups{Group::player, Group::item, Group::object, Group::drivable};

struct Match {
    std::uint32_t index, types;
    constexpr std::uint32_t cursor() const { return types ? index : capacity; }
};

template <class FlagsAt>
constexpr Match seek(std::uint32_t first, std::int32_t count, Group group, FlagsAt flagsAt) {
    auto index = first;
    for (; static_cast<std::int32_t>(index) < count; ++index) {
        auto types = flagsAt(index) & static_cast<std::uint32_t>(group);
        if (types) return {index, types};
    }
    return {index, 0};
}

struct Interval {
    float min, max;

    static constexpr Interval around(double center, double radius) {
        return {static_cast<float>(center - radius), static_cast<float>(center + radius)};
    }
};

struct Sphere {
    double radius;
    float padded;
    std::uint32_t flags;

    static constexpr Sphere create(double radius, double padding, std::uint32_t types) {
        return {radius, static_cast<float>(radius + padding), types | 0x400u};
    }

    static constexpr Sphere resize(double radius, double padding, std::uint32_t previousFlags) {
        return {radius, static_cast<float>(radius + padding), previousFlags | 0x800u};
    }

    constexpr Interval xBounds(double x) const { return Interval::around(x, padded); }
};

struct Query {
    Interval x, z;
    std::uint32_t types;

    static constexpr Query around(double x, double z, double radius, std::uint32_t types) {
        return {Interval::around(x, radius), Interval::around(z, radius), types};
    }
};

struct Cache {
    float x, z, radius;
    std::uint32_t types;

    static constexpr bool valid(float radius, float empty) { return radius != empty; }
    static constexpr bool coversTypes(std::uint32_t cached, std::uint32_t requested) {
        return (cached | requested) == cached;
    }
    static constexpr float margin(float outer, double inner) { return static_cast<float>(outer - inner); }
    static constexpr float delta(double position, double center) { return static_cast<float>(position - center); }
    static constexpr bool containsAxis(float difference, float margin) { return std::fabs(difference) <= margin; }

    constexpr bool contains(float queryX, float queryZ, double queryRadius, std::uint32_t requested,
                            float empty = -1) const {
        if (!valid(radius, empty) || !coversTypes(types, requested)) return false;
        const float room = margin(radius, queryRadius);
        return containsAxis(delta(queryX, x), room) && containsAxis(delta(queryZ, z), room);
    }
};

struct Window {
    std::uint32_t firstEnd{}, lastStart{};
};

// The search includes touching boxes and uses the outermost endpoints as sentinels.
template <class EndAt, class StartAt, class Probe = decltype([](auto, auto) {})>
inline Window narrowZ(Interval z, std::uint32_t last, EndAt endAt, StartAt startAt, Probe probe = {}) {
    Window window;
    if (last == 0) return window;
    for (auto step = last > 1 ? last - 1 : 1;; step = (step + 1) / 2) {
        const auto left = window.firstEnd + step;
        const auto right = window.lastStart + step;
        probe(left, right);
        if (left <= last && z.min > endAt(left - 1)) window.firstEnd = left;
        if (right <= last && z.max >= startAt(right)) window.lastStart = right;
        if (step == 1) return window;
    }
}

enum class Verdict { left, right, wrongType, disabled, hit };

// Read lazily so non-overlapping units need no flag or owner lookup.
template <class MaxX, class MinX, class Flags>
inline Verdict classify(const Query& query, MaxX maxX, MinX minX, Flags flags) {
    if (maxX() < query.x.min) return Verdict::left;
    if (minX() > query.x.max) return Verdict::right;
    const auto types = flags();
    if (!(types & query.types)) return Verdict::wrongType;
    return types & disabled ? Verdict::disabled : Verdict::hit;
}

// Start endpoints are visited in descending order. The end table stores the earliest
// possibly overlapping start, so the scan can stop well before the beginning.
template <class PairedEnd, class Inspect, class Emit>
inline void scan(Window window, std::uint32_t firstStart, PairedEnd endFor, Inspect inspect, Emit emit) {
    if (firstStart > window.lastStart) return;
    for (auto start = window.lastStart;; --start) {
        if (endFor(start) >= window.firstEnd && inspect(start) == Verdict::hit) {
            if (emit(start) == capacity) return;
        }
        if (start == firstStart) return;
    }
}

struct End {
    float z;
    std::uint8_t firstStart;
};

struct Start {
    float z;
    std::uint8_t end, unit;
};

struct Unit {
    Interval x;
    std::uint32_t flags;
};

// Spans describe a single valid sweep index. The result contains unit indices.
inline std::uint32_t collect(const Query& query, std::span<const End> ends, std::span<const Start> starts,
                             std::span<const Unit> units, std::span<std::uint8_t, capacity> result) {
    if (ends.empty() || ends.size() != starts.size() || ends.size() > capacity) return 0;
    const auto window = narrowZ(
        query.z, static_cast<std::uint32_t>(ends.size() - 1), [&](auto i) { return ends[i].z; },
        [&](auto i) { return starts[i].z; });
    std::uint32_t count = 0;
    scan(
        window, ends[window.firstEnd].firstStart, [&](auto i) { return starts[i].end; },
        [&](auto i) {
            const auto index = starts[i].unit;
            if (index >= units.size()) return Verdict::disabled;
            const auto& unit = units[index];
            return classify(query, [&] { return unit.x.max; }, [&] { return unit.x.min; }, [&] { return unit.flags; });
        },
        [&](auto i) {
            result[count++] = starts[i].unit;
            return count;
        });
    return count;
}

}  // namespace port::collision
