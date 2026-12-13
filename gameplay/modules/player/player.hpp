#pragma once

#include <bit>
#include <cstdint>

namespace port::player {
using std::int16_t;
using std::int32_t;
using std::uint16_t;
using std::uint32_t;

enum class Edition { pal, retro };
inline constexpr uint32_t tracking = 1, finished = 2, wrongWay = 4;

struct Counters {
    uint32_t elapsed = 0, leading = 0;
    constexpr void tick(uint32_t flags, bool first) {
        if (!(flags & finished)) {
            if (first) ++leading;
            ++elapsed;
        }
    }
};

struct Segment {
    float length, start;
    int16_t lap;
};

struct Projection {
    float raw, limit;

    // The comparison keeps the raw value for unordered inputs.
    constexpr float current() const { return raw > limit ? limit : raw; }
    constexpr bool improves(float best) const { return current() > best; }
};

// Preserve the chosen payload even when both operands are NaNs.
constexpr float quiet(float value) {
    return std::bit_cast<float>(std::bit_cast<uint32_t>(value) | 0x00400000u);
}

constexpr Projection project(Segment segment, float fraction, float lapLimit, float lap) {
    const float distance = static_cast<float>(double(segment.length) * fraction);
    const float withinLap = segment.start != segment.start ? quiet(segment.start) : static_cast<float>(double(segment.start) + distance);
    return {static_cast<float>(double(lap) + withinLap), static_cast<float>(double(lapLimit) + lap)};
}

struct Vector {
    float x, z;
    constexpr bool nonzero(float zero) const { return x != zero || z != zero; }
};

struct Heading {
    float alongX, dot;
    constexpr bool reversed(float threshold) const { return !(dot > threshold); }
};

constexpr Heading heading(Vector forward, Vector normal) {
    const float x = static_cast<float>(double(normal.x) * forward.x);
    const float z = forward.z != forward.z ? quiet(forward.z) : static_cast<float>(double(normal.z) * forward.z);
    return {x, x != x ? x : static_cast<float>(double(x) + z)};
}

constexpr bool checkHeading(int32_t mode) {
    return mode != 3 && mode != 9 && mode != 10;
}

struct State {
    Counters counters;
    uint32_t flags = 0;
    uint16_t checkpoint = 0;
    Segment segment{};
    float progress = 0, best = 0;
};

// The search and transition are calls into course geometry and lap management.
// A transition may change the lap and segment before measuring progress.
struct Input {
    Edition edition = Edition::pal;
    int32_t mode = 0;
    uint32_t playerType = 0;
    bool first = false;
    bool hasCheckpoints = true, hasPaths = true, blocked = false;
    int16_t found = -1;
    float fraction = 0, lapLimit = 1;
    Segment afterTransition{};
    Vector body{}, normalized{}, normal{};
    bool stageEnabled = true;
    float threshold = 0;
};

struct Events {
    bool searched = false, remoteSearch = false;
    bool transitioned = false, remoteTransition = false;
    bool projected = false, testedHeading = false;
    bool operator==(const Events&) const = default;
};

namespace detail {
template<class Frame>
inline void update(Frame& frame, Edition edition) {
    const bool remote = frame.begin() == 4;
    if (!frame.hasSections() || !frame.trackingEnabled() || frame.blocked()) return;
    const int32_t mode = frame.mode();
    const bool network = mode >= 7 && mode <= 10;
    const auto found = frame.search(network && frame.playerType() == 4);
    if (found == -1) return;
    const bool changed = frame.uninitialized() || frame.checkpoint() != found;
    frame.resolve(changed, edition == Edition::pal && remote);
    frame.measure();
    if (!frame.needsHeading() || !frame.hasDirection()) return;
    if (frame.normalizeAndCheckStage()) frame.updateDirection();
}

struct Local {
    State& player;
    const Input& input;
    Events events{};

    uint32_t begin() {
        player.counters.tick(player.flags, input.first);
        return input.playerType;
    }
    bool hasSections() const { return input.hasCheckpoints && input.hasPaths; }
    bool trackingEnabled() const { return player.flags & tracking; }
    bool blocked() const { return input.blocked; }
    int32_t mode() const { return input.mode; }
    uint32_t playerType() const { return input.playerType; }
    int16_t search(bool remote) {
        events.searched = true;
        events.remoteSearch = remote;
        return input.found;
    }
    bool uninitialized() const { return player.segment.length < 0; }
    uint16_t checkpoint() const { return player.checkpoint; }
    void resolve(bool changed, bool remote) {
        if (changed) {
            events.transitioned = true;
            events.remoteTransition = remote;
            player.segment = input.afterTransition;
            player.checkpoint = static_cast<uint16_t>(input.found);
        }
    }
    void measure() {
        events.projected = true;
        const auto result = project(player.segment, input.fraction, input.lapLimit, player.segment.lap);
        player.progress = result.current();
        if (result.improves(player.best)) player.best = player.progress;
    }
    bool needsHeading() const { return checkHeading(input.mode); }
    bool hasDirection() const { return input.body.nonzero(0); }
    bool normalizeAndCheckStage() const { return input.stageEnabled; }
    void updateDirection() {
        events.testedHeading = true;
        const bool reversed = heading(input.normalized, input.normal).reversed(input.threshold);
        player.flags = reversed ? player.flags | wrongWay : player.flags & ~wrongWay;
    }
};
}  // namespace detail

inline Events advance(State& state, const Input& input) {
    detail::Local frame{state, input};
    detail::update(frame, input.edition);
    return frame.events;
}
}  // namespace port::player
