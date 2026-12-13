#pragma once

#include <algorithm>
#include <cstdint>
#include <span>

namespace port::checkpoint {

struct Progress {
    float pathStart;
    float checkpointStart;
    float position;
    float delta;
};

// Round each product independently. A one-bit change near the finish can change the lap.
constexpr float spacing(float interval, float scale) { return static_cast<float>(double(interval) * scale); }

constexpr float offset(double along, float step) { return static_cast<float>(along != along ? along : along * step); }

constexpr Progress locate(float scale, float step, float pathIndex, float localIndex, float alongOffset,
                          float previous) {
    const float start = spacing(pathIndex, scale);
    const float local = spacing(step, localIndex);
    const float base = static_cast<float>(double(start) + local);
    const float position = base != base ? base : static_cast<float>(double(base) + alongOffset);
    return {start, base, position, static_cast<float>(double(previous) - position)};
}

struct Path {
    float scale;
    float interval;
    std::int8_t order;
    std::uint8_t first;

    constexpr Progress progress(std::uint16_t id, double along, float previous) const {
        const float step = spacing(interval, scale);
        return locate(scale, step, order, id - first, offset(along, step), previous);
    }
};

struct Gate {
    std::uint16_t id;
    std::int8_t key;
    std::int8_t respawn;
    std::span<const std::uint16_t> next;

    bool leadsTo(std::uint16_t other) const { return std::find(next.begin(), next.end(), other) != next.end(); }
};

enum class Limit { reverseJump, forwardJump, forwardWrap, reverseWrap };

struct Limits {
    float reverseJump = -0.6f, forwardJump = 0.6f;
    float forwardWrap = 0.95f, reverseWrap = -0.95f;

    constexpr float operator()(Limit kind) const {
        switch (kind) {
            case Limit::reverseJump:
                return reverseJump;
            case Limit::forwardJump:
                return forwardJump;
            case Limit::forwardWrap:
                return forwardWrap;
            case Limit::reverseWrap:
                return reverseWrap;
        }
        return 0;
    }
};

constexpr bool changesRespawn(std::int8_t id) { return id >= 0; }

// Type 4 players use distance alone. Other players must have reached the last key
// before crossing the line. A backward crossing can undo a lap until the finish.
template <class Passage>
void cross(Passage& p, bool distanceOnly, std::int8_t key, float delta, auto endLap) {
    auto reverse = [&] {
        if (!p.finished()) p.rollback(p.lastKey(true));
    };
    if (distanceOnly) {
        if (delta < p.limit(Limit::reverseJump))
            reverse();
        else if (delta > p.limit(Limit::forwardJump))
            endLap(true);
        return;
    }
    if (key != -1) {
        const auto best = p.bestKey();
        if (key > best)
            p.reach(key);
        else if (best == p.lastKey(false) && ((key == 0 && p.forward()) || delta > p.limit(Limit::forwardWrap))) {
            endLap(false);
        }
        p.remember(key);
    }
    if (p.backward() || delta < p.limit(Limit::reverseWrap)) reverse();
}

struct State {
    std::uint16_t checkpoint, lap;
    std::int8_t respawn, currentKey, highestKey;
    float position;
    bool finished;
};

struct Crossing {
    State& player;
    Gate from, to;
    std::int8_t finalKey;
    bool retroReverseOverride = false;
    Limits limit{};

    bool finished() const { return player.finished; }
    std::int8_t lastKey(bool) const { return finalKey; }
    std::int8_t bestKey() const { return player.highestKey; }
    void reach(std::int8_t key) { player.highestKey = key; }
    void remember(std::int8_t key) { player.currentKey = key; }
    bool forward() const { return from.leadsTo(to.id); }
    bool backward() const {
        return from.key == 0 && ((!to.next.empty() && retroReverseOverride) || to.leadsTo(from.id));
    }
    void rollback(std::int8_t key) {
        player.highestKey = key;
        --player.lap;
    }

    // Lap timing, scoring and finish callbacks belong to the caller.
    template <class EndLap>
    Progress update(Path path, double along, bool distanceOnly, EndLap onEnd) {
        const auto result = path.progress(to.id, along, player.position);
        player.checkpoint = to.id;
        if (changesRespawn(to.respawn)) player.respawn = to.respawn;
        cross(*this, distanceOnly, to.key, result.delta, [&](bool) { onEnd(player); });
        player.position = result.position;
        return result;
    }
};

}  // namespace port::checkpoint
