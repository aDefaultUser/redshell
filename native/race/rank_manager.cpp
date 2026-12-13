#include "rank_manager.hpp"

#include <algorithm>

namespace native::race::cpu {
namespace {

constexpr std::array<std::array<unsigned, 3>, 13> groupSizes{{
    {0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {1, 1, 1}, {2, 1, 1}, {2, 2, 1}, {2, 2, 2},
    {3, 2, 2}, {3, 3, 2}, {3, 3, 3}, {3, 4, 3}, {3, 5, 3}, {3, 6, 3},
}};  // 0x808A2924

constexpr std::uint32_t factorial(unsigned n) {
    std::uint32_t result = 1;
    for (unsigned k = 2; k <= n; ++k) result *= k;
    return result;
}

// 0x807427F8 subtracts in double before rounding.
float gapTo(float lead, float progress) {
    return std::max(static_cast<float>(double(lead) - double(progress)), 0.f);
}

}  // namespace

std::uint32_t Random::next() {
    state = state * 0x690379B2B2E3D431ull + 0x508EBDu;
    return static_cast<std::uint32_t>(state >> 32);
}
std::uint32_t Random::below(std::uint32_t count) {
    return static_cast<std::uint32_t>((std::uint64_t{next()} * count) >> 32);
}
float Random::scaled(float scale) { return scale * (static_cast<float>(next()) * 0x1p-32f); }

void RankManager::init(std::span<const int> positions, std::span<const unsigned> scores,
                       const RankSettings& chosen, Random& random) {
    settings = chosen;
    const std::size_t cpus = std::min<std::size_t>(positions.size(), 12);
    entries.assign(cpus, {});
    order.clear();
    std::vector<bool> taken(cpus);
    // Race 1 fills every group by position. Later races fill the front group by previous
    // score (highest first) and the others at random. Ties go to registration order.
    std::vector<long> keys(cpus);
    for (std::size_t i = 0; i < cpus; ++i)
        keys[i] = settings.firstRace ? long(positions[i]) : -long(i < scores.size() ? scores[i] : 0);
    const auto best = [&] {
        int found = -1;
        for (std::size_t i = 0; i < cpus; ++i)
            if (!taken[i] && (found < 0 || keys[i] < keys[found])) found = int(i);
        return found;
    };
    const auto randomPick = [&] {
        const auto free = static_cast<std::uint32_t>(std::count(taken.begin(), taken.end(), false));
        if (!free) return -1;
        std::uint32_t k = random.below(free);  // 0x80742398
        for (std::size_t i = 0; i < cpus; ++i)
            if (!taken[i] && k-- == 0) return int(i);
        return -1;
    };
    const auto sizes = groupSizes[cpus];
    const auto fill = [&](unsigned g, unsigned first) {
        members[g].clear();
        base[g] = first;
        for (unsigned k = 0; k < sizes[g]; ++k) {
            const int pick = !settings.firstRace && g != front ? randomPick() : best();
            if (pick < 0) continue;
            taken[pick] = true;
            add(g, unsigned(pick));
        }
    };
    fill(front, 1);
    // The front group's slots are the ordinal-th lexicographic permutation of 1..|A| (0x8073F88C),
    // drawn before the other groups are picked.
    const auto size = static_cast<unsigned>(members[front].size());
    std::uint32_t ordinal = random.below(factorial(size)), block = factorial(size);
    std::uint32_t used = 0;
    for (unsigned position = 0; position < size; ++position) {
        block /= size - position;
        const std::uint32_t choice = ordinal / block;
        ordinal -= choice * block;
        unsigned index = 0;
        for (std::uint32_t skipped = 0;; ++index) {
            if (used & (1u << index)) continue;
            if (skipped++ == choice) break;
        }
        used |= 1u << index;
        entries[members[front][position]].slot = index + 1;
    }
    fill(middle, 1 + sizes[front]);
    fill(back, 1 + sizes[front] + sizes[middle]);
    for (unsigned g : {middle, back})
        for (unsigned k = 0; k < members[g].size(); ++k) entries[members[g][k]].slot = base[g] + k;
    current = State::start;
    changing = true;
    ticks = timer = 0;
    allowed = true;
    waning = false;
    frontPhase = middlePhase = {};
    push = {};
}

void RankManager::update(std::span<const RankCpu> cpus, std::vector<RankHuman> humans, bool racing,
                         unsigned lapCount, unsigned tick, Random& random) {
    ticks = tick;
    order.resize(std::min(cpus.size(), entries.size()));
    for (unsigned i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](unsigned a, unsigned b) { return cpus[a].position < cpus[b].position; });
    std::stable_sort(humans.begin(), humans.end(), [](const RankHuman& a, const RankHuman& b) { return a.position < b.position; });
    for (unsigned k = 0; k < order.size(); ++k) entries[order[k]].rank = k + 1;
    for (auto& entry : entries) entry.pulse = 0;
    if (order.empty()) return;
    const float lead = cpus[order[0]].progress;
    if (!humans.empty()) runawayPulse(humans.back().progress - lead);
    for (unsigned i = 0; i < order.size(); ++i) entries[i].gap = gapTo(lead, cpus[i].progress);

    // HSM: a change requested last tick exits, switches and enters before this tick's update.
    if (changing) {
        if (current == State::advantage) {
            for (auto& entry : entries) entry.fraction = entry.bonus = 0;
            allowed = false;  // at most one speed advantage per race
        }
        current = pending;
        changing = false;
        enter(random);
    }
    step(cpus, humans, racing, lapCount, random);

    if (push.state == 1) {
        push.factor = 1;
        advantagePulse(cpus, humans);
    } else if (push.state == 2) {
        push.factor -= 0.0008f;
        if (push.factor < 0) push = {0, 0};
        advantagePulse(cpus, humans);
    }
}

void RankManager::add(unsigned group, unsigned cpu) {
    entries[cpu].group = group;
    entries[cpu].member = static_cast<unsigned>(members[group].size());
    members[group].push_back(cpu);
}

void RankManager::request(State next) {
    pending = next;
    changing = true;
}

// 0x8073FA20: slot = max(rank, |front| + 1).
void RankManager::clamp(unsigned group) {
    const auto open = static_cast<unsigned>(members[front].size()) + 1;
    for (unsigned cpu : members[group]) entries[cpu].slot = std::max(entries[cpu].rank, open);
}

// Two members trade slots: a random member, then a random different one.
void RankManager::swap(unsigned group, Random& random) {
    const auto n = static_cast<std::uint32_t>(members[group].size());
    if (n < 2) return;
    swapWithOther(group, random.below(n), random);
}

void RankManager::swapWithOther(unsigned group, unsigned first, Random& random) {
    const auto& m = members[group];
    const auto n = static_cast<std::uint32_t>(m.size());
    const unsigned other = (first + 1 + random.below(n - 1)) % n;
    std::swap(entries[m[first]].slot, entries[m[other]].slot);
}

// The middle and back groups are rebuilt from the standings, keeping the middle group's size.
void RankManager::regroup() {
    const auto middleSize = members[middle].size();
    std::vector<unsigned> pool;
    for (unsigned cpu : order)
        if (entries[cpu].group != front) pool.push_back(cpu);
    members[middle].clear();
    members[back].clear();
    for (std::size_t k = 0; k < pool.size(); ++k) add(k < middleSize ? middle : back, pool[k]);
}

void RankManager::enter(Random& random) {
    const unsigned mode = std::min(settings.cpuMode, 2u);
    switch (current) {
        case State::start:
            allowed = random.below(100) < std::array{60u, 80u, 80u}[mode];
            break;
        case State::calm:
            timer = 300 + random.below(300);
            break;
        case State::shuffle: {
            regroup();
            for (unsigned g = front; g <= back; ++g) {
                unsigned slot = base[g];
                for (unsigned cpu : order)
                    if (entries[cpu].group == g) entries[cpu].slot = slot++;
            }
            frontPhase = middlePhase = {};
            const unsigned maximum = std::array{100u, 120u, 140u}[mode];
            timer = (30 + random.below(maximum - 30)) * 60;  // absolute tick
            break;
        }
        case State::advantage: {
            constexpr std::array slots{1u, 2u, 4u};
            constexpr std::array offsets{0.5f, 0.f, 0.f}, scales{1.f, 2.f, 4.f};
            for (unsigned g = front; g <= back; ++g)
                for (unsigned cpu : members[g]) {
                    entries[cpu].slot = slots[g];
                    entries[cpu].fraction = offsets[g] + float(std::uint32_t(random.scaled(scales[g])));
                }
            const float bonusScale = std::array{8.f, 9.f, 10.f}[std::min(settings.engineClass, 2u)];
            for (auto& entry : entries) entry.bonus = float(std::uint32_t(random.scaled(bonusScale)));
            timer = ticks + (std::array{30u, 40u, 50u}[mode] + random.below(20)) * 60;
            if (push.state == 0) push.state = 1;
            waning = false;
            break;
        }
    }
}

void RankManager::step(std::span<const RankCpu> cpus, std::span<const RankHuman> humans, bool racing,
                       unsigned lapCount, Random& random) {
    switch (current) {
        case State::start:
            if (racing) request(State::calm);
            break;
        case State::calm:
            clamp(middle);
            clamp(back);
            if (timer < ticks) request(State::shuffle);
            break;
        case State::shuffle:
            stepFront(cpus, lapCount, random);
            stepMiddle(random);
            clamp(back);
            if (ticks % 300 == 0) regroup();
            // The best human starting the final lap cancels a pending advantage in modes 0 and 1.
            if (allowed && settings.cpuMode <= 1 && !humans.empty() && humans.front().lap == lapCount) allowed = false;
            if (allowed && timer < ticks) request(State::advantage);
            break;
        case State::advantage:
            if (!waning) {
                if (timer < ticks) {
                    if (push.state == 1) push.state = 2;
                    waning = true;
                }
            } else {
                for (auto& entry : entries) entry.bonus = std::max(entry.bonus - 0.005f, 0.f);
                if (timer + 1200 < ticks) request(State::shuffle);
            }
            break;
    }
}

// 0x807404C8. Mode 2 swaps two members every 601 ticks. Modes 1 and 3 do the same until the
// slot-1 holder starts the final lap, then keep the first member off slot 1 (mode 1) or on it
// (mode 3). Mode 0 never changes the front group. Modes 0, 1 and 3 are decomp only.
void RankManager::stepFront(std::span<const RankCpu> cpus, unsigned lapCount, Random& random) {
    const auto& m = members[front];
    const unsigned mode = settings.frontMode;
    if (m.empty() || mode == 0) return;
    const auto holder = [&] { return std::find_if(m.begin(), m.end(), [&](unsigned c) { return entries[c].slot == 1; }); };
    if (++frontPhase.counter > 600) {
        swap(front, random);
        if (frontPhase.phase == 1 && m.size() > 1) {
            if (mode == 1 && entries[m[0]].slot == 1) swapWithOther(front, 0, random);
            if (mode == 3 && entries[m[0]].slot != 1 && holder() != m.end())
                std::swap(entries[m[0]].slot, entries[*holder()].slot);
        }
        frontPhase.counter = 0;
    }
    if (mode != 2 && frontPhase.phase == 0 && holder() != m.end() && cpus[*holder()].lap == lapCount) {
        frontPhase.phase = 1;
        frontPhase.counter = mode == 1 ? 300 : 120;
    }
}

// 0x8074080C: swap, hold for 601 ticks, follow the standings for 241 ticks, repeat.
void RankManager::stepMiddle(Random& random) {
    if (members[middle].empty()) return;
    auto& [phase, counter] = middlePhase;
    if (phase == 0) {
        swap(middle, random);
        counter = 0;
        phase = 1;
    } else if (phase == 1) {
        if (++counter > 600) counter = 0, phase = 2;
    } else {
        clamp(middle);
        if (++counter > 240) phase = 0;
    }
}

// 0x80742944 (decomp only): every CPU speeds up when the last human leads the lead CPU.
void RankManager::runawayPulse(float lead) {
    if (!(lead > 6400.f)) return;
    const float f = std::clamp((lead - 6400.f) / 6400.f, 0.f, 1.f);
    const float add = f * std::array{8.f, 10.f, 12.f}[std::min(settings.engineClass, 2u)];
    for (auto& entry : entries) entry.pulse += add;
}

// 0x807434D0 (decomp only): during a speed advantage the top three CPUs chase the best
// human's base speed plus an offset that depends on that human's position.
void RankManager::advantagePulse(std::span<const RankCpu> cpus, std::span<const RankHuman> humans) {
    if (humans.empty() || order.empty()) return;
    const RankHuman& human = humans.front();
    if (human.position > 4) return;
    const float lead = human.progress - cpus[order[0]].progress;
    if (!(-8000.f < lead)) return;
    std::array<float, 3> targets{};
    if (human.position == 1) {
        const unsigned e = std::min(settings.engineClass, 2u);
        const float f = std::clamp((lead - 500.f) / (6400.f - 500.f), 0.f, 1.f);
        const float lo = std::array{2.f, 3.f, 4.f}[e], hi = std::array{8.f, 10.f, 12.f}[e];
        const float v = lo + f * (hi - lo);
        targets = {v, 0.5f * v, 0.2f * v};
    } else {
        targets = {std::array{12.f, 4.f, -0.5f, -2.f, -4.f}[std::max(human.position, 0)], -1.f, -1.f};
    }
    for (unsigned k = 0; k < 3 && k < order.size(); ++k) {
        if (k > 0 && !(targets[k] > 0)) continue;
        const unsigned cpu = order[k];
        entries[cpu].pulse += (human.baseSpeed + targets[k] - cpus[cpu].previousTarget) * push.factor;
    }
}

}  // namespace native::race::cpu
