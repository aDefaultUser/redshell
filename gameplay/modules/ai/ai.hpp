#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>

namespace port::ai {

using std::int32_t;
using std::uint32_t;

// A standings update may change the group size. Query it again after each assignment.
template<class Size, class Assign>
inline uint32_t assignTargets(Size size, uint32_t initial, bool consecutive, Assign assign) {
    uint32_t index = 0;
    while (static_cast<int32_t>(index) < size()) {
        assign(index, initial);
        if (consecutive) ++initial;
        ++index;
    }
    return index;
}

template<class Size, class CurrentRank, class Assign>
inline uint32_t limitTargets(Size size, int32_t minimum, CurrentRank rank, Assign assign) {
    uint32_t index = 0;
    while (static_cast<int32_t>(index) < size()) {
        const int32_t current = rank(index);
        assign(index, current);
        if (current < minimum) assign(index, minimum);
        ++index;
    }
    return index;
}

struct GroupResult {
    uint32_t visited;
    uint32_t nextRank;
};

template<class Size, class InGroup, class Assign>
inline GroupResult rankInStandingsOrder(Size size, uint32_t nextRank, InGroup inGroup, Assign assign) {
    uint32_t index = 0;
    while (static_cast<int32_t>(index) < size()) {
        if (inGroup(index)) assign(index, nextRank++);
        ++index;
    }
    return {index, nextRank};
}

template<class Target>
inline std::optional<uint32_t> findTarget(int32_t size, uint32_t wanted, Target target) {
    for (int32_t index = 0; index < size; ++index)
        if (target(index) == wanted) return index;
    return std::nullopt;
}

struct Gap {
    float difference;
    float distance;
};

inline Gap gapToLeader(double leader, double progress, float minimum) {
    const float difference = static_cast<float>(leader - progress);
    return {difference, std::max(difference, minimum)};
}

inline constexpr uint32_t permutationCount(uint32_t size) {
    const auto limit = static_cast<int32_t>(size + 1);
    uint32_t count = 1;
    for (int32_t factor = 2; factor < limit && count != 0; ++factor) count *= factor;
    return count;
}

// A permutation's ordinal selects a block for the first rank, then a sub-block
// for each subsequent rank. Ranks in the race are numbered from one.
class RankPermutation {
public:
    struct Step {
        uint32_t index;
        uint32_t choice;
        uint32_t skipped;
        uint32_t lastBit;
    };

    constexpr RankPermutation(uint32_t size, uint32_t ordinal)
        : size_(size), ordinal_(ordinal), blockSize_(permutationCount(size)) {}

    constexpr uint32_t position() const { return position_; }
    constexpr uint32_t ordinal() const { return ordinal_; }
    constexpr uint32_t used() const { return used_; }
    constexpr uint32_t blockSize() const { return blockSize_; }
    constexpr bool done() const { return static_cast<int32_t>(position_) >= static_cast<int32_t>(size_); }

    constexpr Step next() {
        if (done()) return {size_, 0, 0, 0};
        blockSize_ = quotient(blockSize_, size_ - position_);
        const uint32_t choice = quotient(ordinal_, blockSize_);
        uint32_t index = 0;
        uint32_t skipped = 0;
        uint32_t bit = 0;
        for (; index < size_; ++index) {
            bit = static_cast<uint32_t>(std::uint64_t{1} << (index % 64));
            if (used_ & bit) continue;
            if (skipped == choice) {
                used_ |= bit;
                break;
            }
            ++skipped;
        }
        ordinal_ -= choice * blockSize_;
        ++position_;
        return {index, choice, skipped, bit};
    }

private:
    // Up to twelve racers fit a signed factorial. Retain defined behavior when
    // an out-of-range group size overflows the count or produces an empty block.
    static constexpr uint32_t quotient(int32_t value, int32_t divisor) {
        if (!divisor || (value == std::numeric_limits<int32_t>::min() && divisor == -1))
            return value < 0 ? ~0u : 0u;
        return static_cast<uint32_t>(value / divisor);
    }

    uint32_t size_;
    uint32_t ordinal_;
    uint32_t blockSize_;
    uint32_t position_ = 0;
    uint32_t used_ = 0;
};

inline constexpr bool teammates(int32_t team, int32_t other) {
    return team >= 0 && team == other;
}

struct Airtime {
    int32_t previous;
    uint32_t remaining;

    template<class Duration>
    constexpr bool startWindow(bool landed, int32_t threshold, Duration duration) {
        if (!landed || previous <= threshold) return false;
        remaining = duration();
        return true;
    }

    constexpr uint32_t advance(int32_t current) {
        previous = current;
        const uint32_t decremented = remaining - 1;
        remaining = static_cast<int32_t>(decremented) < 0 ? 0 : decremented;
        return decremented;
    }
};

struct TrickDecision {
    bool allowed;
    uint32_t blocker;
};

template<class IsBlocked>
inline TrickDecision canTrick(uint32_t flags, IsBlocked blocked) {
    constexpr uint32_t trickAvailable = 0x00800000u;
    constexpr uint32_t trickDisabled = 0x40000000u;
    if (!(flags & trickAvailable)) return {false, 0};
    if (flags & trickDisabled) return {false, trickDisabled};
    if (blocked()) return {false, 1};
    return {true, 0};
}

struct Difficulty {
    uint32_t engine;
    uint32_t cpu;

    constexpr uint32_t index() const {
        return engine < 3 && cpu < 3 ? 3 * engine + cpu : 0;
    }
    constexpr uint32_t requestedLevel(uint32_t mode) const {
        return mode == 0 || mode == 7 ? engine : cpu;
    }
    constexpr uint32_t level(uint32_t mode) const {
        return std::min(2u, requestedLevel(mode));
    }
};

struct PathOffset {
    float sum;
    float value;
};

inline PathOffset addPathOffset(float current, double amount, float limit) {
    const float sum = static_cast<float>(current + amount);
    // The upper comparison wins even for a negative limit.
    return {sum, sum > limit ? limit : sum < -limit ? -limit : sum};
}

} // namespace port::ai
