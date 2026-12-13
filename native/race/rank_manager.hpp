#pragma once

// Enemy::AIRankManager (StaticR 0x8073F43C..0x80743470, identical in PAL and Retro Rewind),
// ported from a reference model that replays both recorded offline study runs exactly. It
// gives each CPU a target slot, fraction, gap, bonus and pulse for the speed cap.

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace native::race::cpu {

// Util::Random (0x80555578). The race shares one stream; each draw returns the new high word.
struct Random {
    std::uint64_t state{};

    std::uint32_t next();
    std::uint32_t below(std::uint32_t count);  // [0, count), 0 for a count of 0
    float scaled(float scale);                 // [0, scale)
};

// Front group behaviour (0x80739A7C) from the best human and best CPU previous GP scores.
constexpr unsigned frontMode(int humanScore, int cpuScore, bool modeFlag2) {
    const int lead = humanScore - cpuScore;
    return modeFlag2 ? 2 : lead < -3 ? 1 : lead < 4 ? 2 : 3;
}

struct RankSettings {
    unsigned engineClass{};  // 0..2
    unsigned cpuMode{};      // 0..2
    bool firstRace{true};    // RaceConfig+0xB8C == 0
    unsigned frontMode{2};
};

struct RankCpu {             // per tick, in registration (player index) order
    int position{};          // race position including humans
    float progress{};        // completion * mean lap length
    unsigned lap{1};
    float previousTarget{};  // speed target from the previous speed cap
};

struct RankHuman {
    int position{};
    float progress{};
    unsigned lap{1};
    float baseSpeed{};
};

struct RankEntry {
    unsigned group{}, member{};  // front 0, middle 1, back 2, and index within the group
    unsigned rank{};             // CPU-only standing, 1 = lead CPU
    unsigned slot{};
    float fraction{}, gap{}, bonus{}, pulse{};
};

class RankManager {
public:
    enum class State { start, calm, shuffle, advantage };

    // 0x80741568. positions and previous GP scores are per CPU.
    void init(std::span<const int> positions, std::span<const unsigned> scores, const RankSettings&, Random&);
    // 0x80741660 for one tick, before any CPU computes its speed cap. tick is the manager's
    // counter, which equals gridTick when the first update runs at gridTick 0.
    void update(std::span<const RankCpu> cpus, std::vector<RankHuman> humans, bool racing, unsigned lapCount,
                unsigned tick, Random&);

    const RankEntry& entry(unsigned cpu) const { return entries.at(cpu); }
    State state() const { return current; }
    bool advantageAllowed() const { return allowed; }

private:
    enum Group : unsigned { front, middle, back };
    struct Phase {
        unsigned phase{}, counter{};
    };
    struct Push {
        unsigned state{};
        float factor{1};
    };

    void add(unsigned group, unsigned cpu);
    void request(State next);
    void clamp(unsigned group);
    void swap(unsigned group, Random&);
    void swapWithOther(unsigned group, unsigned first, Random&);
    void regroup();
    void enter(Random&);
    void step(std::span<const RankCpu>, std::span<const RankHuman>, bool racing, unsigned lapCount, Random&);
    void stepFront(std::span<const RankCpu>, unsigned lapCount, Random&);
    void stepMiddle(Random&);
    void runawayPulse(float lead);
    void advantagePulse(std::span<const RankCpu>, std::span<const RankHuman>);

    RankSettings settings{};
    std::vector<RankEntry> entries;
    std::array<std::vector<unsigned>, 3> members;
    std::array<unsigned, 3> base{};
    std::vector<unsigned> order;  // CPUs by position, lead first
    State current{State::start}, pending{State::start};
    bool changing{}, allowed{true}, waning{};
    unsigned ticks{}, timer{};
    Phase frontPhase{}, middlePhase{};
    Push push{};
};

}  // namespace native::race::cpu
