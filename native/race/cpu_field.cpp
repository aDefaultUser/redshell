#include "cpu_field.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <stdexcept>

#include "driver.hpp"
#include "engine_class.hpp"
#include "physics_math.hpp"

namespace native::race {
namespace cpu {
namespace {

constexpr float epsilon = 1.1920929e-07f;
constexpr Vec3 upAxis{0, 1, 0};

// fctiwz saturates and maps NaN to the most negative integer.
std::int32_t truncate(float value) {
    if (!(value >= -2147483648.f)) return std::numeric_limits<std::int32_t>::min();
    if (value >= 2147483648.f) return std::numeric_limits<std::int32_t>::max();
    return static_cast<std::int32_t>(value);
}

}  // namespace

Vec3 normalise(Vec3 v) {
    const float size = std::sqrt(dot(v, v));
    return size > epsilon ? v * (1 / size) : v;
}

float lateralDelta(Random& random) {
    // __cvt_fp2unsigned of a value in [0, 200).
    return static_cast<float>(static_cast<std::uint32_t>(random.scaled(200))) - 100;
}

float bumpDelta(float lateralImpulse) {
    // 0x8073D1F0: 500 below a projection of 5, 650 above 15, away from the push.
    const float size = std::abs(lateralImpulse);
    const float magnitude = size < 5 ? 500 : size > 15 ? 650 : 500 + (size - 5) * (150.f / 10);
    return lateralImpulse > 0 ? -magnitude : magnitude;
}

float startingOffset(unsigned startRank, bool pole, float limit) {
    int column = static_cast<int>((startRank - 1) % 3) - 1;
    if (pole) column = -column;
    return static_cast<float>(column) * (0.5f * limit);
}

float clampOffset(float offset, float limit) {
    if (!(offset <= limit)) return limit;
    return offset < -limit ? -limit : offset;
}

int lane(float offset, float limit) {
    // The sum wraps like the original 32-bit addition before the clamp.
    const auto sum = static_cast<std::int32_t>(static_cast<std::uint32_t>(truncate(6 * (offset / limit) - 0.5f)) + 6u);
    return std::clamp(sum, 0, 11);
}

float freeLane(float offset, float limit, const std::array<bool, 12>& taken) {
    const int own = lane(offset, limit);
    if (!taken[own]) return offset;
    for (int step : {2, -2, 3, -3, 1, -1, 4, -4, 5, -5, 6, -6, 7, -7, 8, -8, 9, -9, 10, -10}) {
        const int candidate = std::clamp(own + step, 0, 11);
        if (!taken[candidate]) return limit * ((0.5f + static_cast<float>(candidate - 6)) / 6);
    }
    return offset;
}

float cornerAngle(Vec3 previous, Vec3 current, Vec3 next) {
    Vec3 incoming = current - previous, outgoing = next - current;
    incoming.y = outgoing.y = 0;
    if (dot(incoming, incoming) > epsilon) incoming = normalise(incoming);
    outgoing = normalise(outgoing);
    const float angle = std::acos(std::clamp(dot(incoming, outgoing), -1.f, 1.f));
    return dot(cross(upAxis, current - previous), outgoing) > 0 ? -angle : angle;
}

Vec3 targetPoint(Vec3 current, Vec3 next, float offset, float limit, float corner, float bias) {
    const Vec3 side = normalise(cross(normalise(next - current), upAxis));
    if (std::abs(corner) >= 0.3f) offset = limit * (corner <= 0 ? -bias : bias) + offset * (1 - std::abs(bias));
    return current + side * offset;
}

bool reached(Vec3 target, Vec3 previous, Vec3 current, Vec3 next, int mode, float radius, Vec3 position) {
    const Vec3 toTarget = target - position;
    if (std::sqrt(dot(toTarget, toTarget)) < radius) return true;
    Vec3 direction = normalise(next - current);
    if (mode == 1) {
        Vec3 back = current - previous;
        if (dot(back, back) > epsilon) {
            back = normalise(back);
            const Vec3 sum = direction + back;
            direction = dot(sum, sum) > epsilon ? sum : back;
        }
    } else if (mode != 2) {
        return false;
    }
    if (!(dot(direction, direction) > epsilon)) return false;
    // 0x8073BD50 forms an endpoint target + direction in single precision and subtracts the
    // target again, so the tested direction carries that rounding.
    const Vec3 end = target + direction;
    return !(dot(end - target, position - target) < 0);
}

float decayWeight(unsigned engineClass, unsigned cpuMode) {
    static constexpr std::array<float, 9> weights{2.5f, 4, 5.5f, 3.5f, 5, 6.5f, 4.5f, 6, 7.5f};
    return engineClass < 3 && cpuMode < 3 ? weights[3 * engineClass + cpuMode] : weights[0];
}

float speedTarget(const SpeedInputs& in) { return in.weight * in.decay + 70 * in.scale + in.param[0]; }

float speedCap(const SpeedInputs& in) {
    // 0x808CB518. The original reads one word past the end for a positive fraction at
    // slot 12; here the neighbours stay inside the table.
    static constexpr std::array<float, 13> slots{-1, -0.5f, 1, 2, 3.1f, 4.3f, 5.5f, 6.8f, 8.1f, 9.4f, 10.8f, 12.2f, 13.6f};
    float speed = speedTarget(in) + in.pulse;
    if (in.rank != 1) {
        const float base = in.bonus + speed;
        const unsigned slot = std::min(in.slot, 12u);
        const float own = slots[slot];
        float blend = own;
        if (in.slotFraction < 0)
            blend = own + -1 * in.slotFraction * (slots[slot ? slot - 1 : 0] - own);
        else if (in.slotFraction > 0)
            blend = own + in.slotFraction * (slots[std::min(slot + 1, 12u)] - own);
        const float difference = 4500 * in.param[1] * blend - in.gap;
        const float weight = std::clamp(std::abs(difference) / 4800, 0.f, 1.f);
        speed = difference <= 0 ? base + weight * ((base + in.catchUp) - base)
                                : base + weight * in.ramp * (in.param[2] - base);
    }
    return in.slow ? speed * 0.8f : speed;
}

float meanLapLength(const CourseRoute& route) {
    const auto& gates = route.checkpoints;
    int finish = -1;
    for (std::size_t i = 0; i < gates.size(); ++i)
        if (gates[i].key == 0) finish = static_cast<int>(i);
    if (finish < 0) return 0;

    // Successors as in fn_1_5270: the gate's own link, otherwise the first gate of each
    // following group. Each link carries the 2D distance between gate midpoints.
    struct Link {
        std::size_t gate;
        float distance;
    };
    std::vector<std::vector<Link>> links(gates.size());
    const auto midpoint = [&](std::size_t i) {
        return Vec2{(gates[i].left.x + gates[i].right.x) * 0.5f, (gates[i].left.z + gates[i].right.z) * 0.5f};
    };
    for (std::size_t i = 0; i < gates.size(); ++i) {
        std::vector<std::size_t> next;
        if (gates[i].next != 255) {
            next.push_back(gates[i].next);
        } else {
            for (const auto& group : route.checkpointGroups) {
                if (i < group.start || i >= std::size_t{group.start} + group.count) continue;
                for (auto id : group.next)
                    if (id != 255 && id < route.checkpointGroups.size()) next.push_back(route.checkpointGroups[id].start);
                break;
            }
        }
        const Vec2 from = midpoint(i);
        for (auto gate : next) {
            if (gate >= gates.size()) continue;
            const Vec2 to = midpoint(gate);
            const float dx = to.x - from.x, dz = to.z - from.z;
            // EGG::Vector2f::normalise uses the hardware reciprocal root estimate.
            links[i].push_back({gate, course::math::root(dx * dx + dz * dz)});
        }
    }

    // The original recurses until it returns to the finish gate. Each gate's mean is the
    // same wherever it is reached, so memoizing keeps its rounding. A loop that never
    // reaches the finish contributes nothing instead of recursing forever.
    enum class Mark : std::uint8_t { none, active, done };
    std::vector<Mark> marks(gates.size());
    std::vector<float> mean(gates.size());
    const auto measure = [&](auto& self, std::size_t gate) -> float {
        if (marks[gate] == Mark::done) return mean[gate];
        if (marks[gate] == Mark::active || links[gate].empty()) return 0;
        marks[gate] = Mark::active;
        float sum = 0;
        for (const auto& link : links[gate]) {
            sum += link.distance;
            if (link.gate != static_cast<std::size_t>(finish)) sum += self(self, link.gate);
        }
        mean[gate] = sum / static_cast<float>(links[gate].size());
        marks[gate] = Mark::done;
        return mean[gate];
    };
    return measure(measure, static_cast<std::size_t>(finish));
}

}  // namespace cpu

namespace {

course::Position3 position3(Vec3 v) { return {v.x, v.y, v.z}; }
Vec3 vec3(course::Position3 p) { return {p[0], p[1], p[2]}; }

// kartAISpdParam.bin: 12-byte big-endian rows of (base, gap scale, slow speed), four per course.
std::array<float, 3> speedRow(const course::CourseAssets& assets, unsigned courseId, unsigned speedClass) {
    std::array<float, 3> row{};
    const auto* table = assets.find("kartAISpdParam.bin");
    const std::size_t offset = (std::size_t{courseId} * 4 + speedClass) * 12;
    if (!table || table->size() < offset + 12) return row;
    for (unsigned i = 0; i < 3; ++i) {
        const auto* b = table->data() + offset + 4 * i;
        row[i] = std::bit_cast<float>(std::uint32_t{b[0]} << 24 | std::uint32_t{b[1]} << 16 | std::uint32_t{b[2]} << 8 | b[3]);
        if (!std::isfinite(row[i])) return {};
    }
    return row;
}

// kartAIActionParam.bin: 12 ranks of 8 floats per CPU mode, which the game truncates to bytes.
cpu::Actions actionRow(const course::CourseAssets& assets, unsigned cpuMode, unsigned rank) {
    const auto* table = assets.find("kartAIActionParam.bin");
    const std::size_t offset = (std::size_t{cpuMode} * 12 + std::min(rank, 12u) - 1) * 32;
    if (!table || rank == 0 || table->size() < offset + 32) return {};
    cpu::Actions chances{};
    for (unsigned i = 0; i < chances.size(); ++i) {
        const auto* b = table->data() + offset + 4 * i;
        const float value =
            std::bit_cast<float>(std::uint32_t{b[0]} << 24 | std::uint32_t{b[1]} << 16 | std::uint32_t{b[2]} << 8 | b[3]);
        chances[i] = value >= 1 && value < 256 ? static_cast<std::uint8_t>(value) : 0;
    }
    return chances;
}

// 0x808CA690: signed halfwords by launch level + 1, burnout first. Level 0 never passes.
constexpr std::array<std::int16_t, 7> throttleAfter{130, 999, 156, 150, 144, 138, 134};

}  // namespace

CpuField::CpuField(const CourseRoute& route, const course::CourseAssets& assets, const Selection& selection,
                   const rider::Grid& grid, bool retro, std::uint32_t seed)
    : areas(route.areas), stream{seed}, laps(route.stage.laps), pole(route.stage.pole == 1),
      mirror(!retro && selection.mirror), paths(route, assets.members) {
    // Retro Rewind reads kartAISpdParamRR.bin only with its setting 0x63001, which the
    // offline study had off. Its CommonAssets overlay already supplies the action table.
    const auto live = race::engineClass(selection, retro, route.stage.speedFactor);
    const unsigned engineClass = live.engine;
    speedScale = live.speed.scale;
    engine = engineClass;
    // GP CPU mode, port::ai::Difficulty::level. A VS series chooses its own.
    mode = selection.cpuMode ? std::min(*selection.cpuMode, 2u) : engineClass;
    weight = cpu::decayWeight(engineClass, mode);
    // Mode 1 reads a runtime global (0x809C2BD8) that held 0 in the Retro run.
    static constexpr std::array<float, 3> biases{-0.3f, 0, 0.7f};
    bias = biases[mode];
    param = speedRow(assets, assets.courseId, !retro && selection.mirror ? 3 : engineClass);
    meanLap = cpu::meanLapLength(route);
    for (unsigned place = 1; place <= actions.size(); ++place) actions[place - 1] = actionRow(assets, mode, place);
    for (unsigned i = 0; i < count; ++i) bikes[i] = grid[i + 1].vehicleId >= 18;

    // Point indices are bytes in the original, so at most 255 points are addressable.
    const std::size_t pointCount = std::min<std::size_t>(route.enemyPoints.size(), 255);
    points.reserve(pointCount);
    for (std::size_t i = 0; i < pointCount; ++i) {
        const auto& p = route.enemyPoints[i];
        points.push_back(
            {p.position, 50 * p.scale, static_cast<std::int16_t>(p.setting1) == 1, p.setting1, p.setting2, p.setting3, {}});
    }
    for (const auto& group : route.enemyGroups) {
        const std::size_t last = std::size_t{group.start} + group.count - 1;
        for (std::size_t i = group.start; i < last && i + 1 < pointCount; ++i)
            points[i].successors.push_back(static_cast<std::uint8_t>(i + 1));
        if (last >= pointCount) continue;
        for (auto id : group.next)
            if (id != 255 && id < route.enemyGroups.size() && route.enemyGroups[id].start < pointCount)
                points[last].successors.push_back(route.enemyGroups[id].start);
    }

    // Setup draws in player index order, player first, as observed in both study runs. Every
    // racer starts from enemy point 0 (the literal at 0x80536828), wherever its grid slot is.
    for (unsigned racer = 0; racer < grid.size(); ++racer) {
        const unsigned slot = std::min(grid[racer].gridSlot, 11u);
        const Route setup = hasRoute() ? setupRoute(0, slot + 1) : Route{};
        if (racer) field[racer - 1].route = setup;
    }

    // Rank manager init (front group permutation draw), then its first update at gridTick 0
    // (Start state draw), before the start boost draws. PAL filled the groups by grid
    // position; Retro filled them in registration order, as if all positions were equal.
    std::array<int, count> positions{};
    std::array<cpu::RankCpu, count> standings{};
    for (unsigned i = 0; i < count; ++i) {
        positions[i] = retro ? 0 : int(grid[i + 1].gridSlot + 1);
        standings[i].position = int(grid[i + 1].gridSlot + 1);
    }
    std::array<unsigned, count> scores{};
    std::copy(selection.previousPoints.begin() + 1, selection.previousPoints.end(), scores.begin());
    const unsigned leader = *std::max_element(scores.begin(), scores.end());
    const unsigned front = cpu::frontMode(int(selection.previousPoints[0]), int(leader), false);
    manager.init(positions, scores, {engineClass, mode, selection.round == 0, front}, stream);
    manager.update(standings, {{int(grid[0].gridSlot + 1), 0, 1, 0}}, false, laps, 0, stream);
    // The human base speed only feeds the advantage push (decomp only).
    if (const auto *karts = assets.find("kartParam.bin"), *drivers = assets.find("driverParam.bin"); karts && drivers)
        humanBaseSpeed =
            course::DriverStats(*karts, *drivers, grid[0].vehicleId, grid[0].driverId, live.speed).topSpeed;
    // Start boost (0x8073EE8C). The fixed level applies when this+4 == 1, a field whose
    // writer was not found. Treating it as front-group membership (inference) matches all
    // 13 boosting CPUs in both runs; slot <= 2 would fit them equally.
    for (unsigned i = 0; i < count; ++i) {
        const auto& chances = actions[std::min(grid[i + 1].gridSlot, 11u)];
        const unsigned roll = stream.below(100);
        auto& boost = field[i].startBoost;
        if (roll < chances[0]) {
            const unsigned level = stream.below(3) + 1 + mode;
            boost = static_cast<int>(manager.entry(i).group == 0 ? 3 + mode : level);
        } else {
            boost = roll < chances[0] + chances[1] ? -1 : 0;
        }
    }
}

std::uint8_t CpuField::chooseBranch(std::span<const std::uint8_t> successors, bool shortcut) {
    // 0x8073D3B4 with PH+0x21 clear (as for every observed CPU). Points whose setting1 is 1 are
    // shortcut candidates. With the shortcut flag and at least one candidate, one draw picks
    // among the candidates (0x8073D520); otherwise one draw picks among the rest (0x8073D538).
    // The draw happens even when there is nothing to pick, which then selects the first successor.
    std::uint32_t candidates = 0;
    for (auto s : successors) candidates += points[s].preferred;
    const bool take = shortcut && candidates > 0;
    const std::uint32_t pick = stream.below(take ? candidates : std::uint32_t(successors.size()) - candidates);
    std::uint32_t seen = 0;
    for (std::size_t i = 0; i < successors.size(); ++i) {
        if (points[successors[i]].preferred != take) continue;
        if (seen++ == pick) return static_cast<std::uint8_t>(i);
    }
    return 0;
}

std::uint8_t CpuField::follower(std::uint8_t point, std::uint8_t lap, bool shortcut) {
    // enable.rgrp leaves out links into groups closed on this lap before the draw.
    const auto successors = paths.open(course::PathGroups::Kind::enemy, points[point].successors, lap);
    // The original returns 255 at a dead end and then reads outside the point list.
    if (successors.empty()) return point;
    return successors[successors.size() > 1 ? chooseBranch(successors, shortcut) : 0];
}

CpuField::Route CpuField::setupRoute(std::uint8_t start, unsigned startRank) {
    Route route;
    route.previous = route.current = start;
    route.earlier = {start, start};
    // Every racer is on its grid, before the first crossing.
    route.next = follower(start, paths.lap({}), false);
    route.limit = points[start].limit;
    route.offset = cpu::clampOffset(cpu::startingOffset(startRank, pole, route.limit) + cpu::lateralDelta(stream),
                                    route.limit);
    route.target = cpu::targetPoint(points[start].position, points[route.next].position, route.offset, route.limit,
                                    0, bias);
    return route;
}

void CpuField::advanceRoute(unsigned index) {
    auto& route = field[index].route;
    route.radius = 1000;
    route.mode = 1;
    const std::uint8_t next = follower(route.next, field[index].pathLap, field[index].items.shortcut());
    route.leftSetting1 = points[route.current].setting;
    route.leftSetting3 = points[route.current].setting3;
    route.earlier = {route.previous, route.earlier[0]};
    route.previous = route.current;
    route.current = route.next;
    route.next = next;
    route.switched = true;
    route.previousCorner = route.corner;
    route.limit = points[route.current].limit;
    route.offset = cpu::clampOffset(route.offset + cpu::lateralDelta(stream), route.limit);
    route.offset = freeLane(index);
    const Vec3 previous = points[route.previous].position, current = points[route.current].position,
               following = points[route.next].position;
    route.corner = route.previous == route.current || route.next == route.current
                       ? 0
                       : cpu::cornerAngle(previous, current, following);
    route.target = cpu::targetPoint(current, following, route.offset, route.limit, route.corner, bias);
}

float CpuField::freeLane(unsigned index) const {
    const auto& route = field[index].route;
    std::array<bool, 12> taken{};
    for (unsigned other = 0; other < count; ++other)
        if (other != index && field[other].route.current == route.current)
            taken[cpu::lane(field[other].route.offset, route.limit)] = true;
    return cpu::clampOffset(cpu::freeLane(route.offset, route.limit, taken), route.limit);
}

void CpuField::forceRoute(unsigned index, std::uint8_t point) {
    // Every route point becomes the given one, the path keeps its initial mode and the offset
    // draws from 0 before the lane avoidance. The next decisions see a point change with both
    // corner angles cleared.
    auto& route = field[index].route;
    route.radius = 1000;
    route.mode = Route{}.mode;
    route.previous = route.current = point;
    route.earlier = {point, point};
    route.leftSetting1 = route.leftSetting3 = 0;
    route.next = follower(point, field[index].pathLap, field[index].items.shortcut());
    route.limit = points[point].limit;
    route.offset = cpu::clampOffset(cpu::lateralDelta(stream), route.limit);
    route.offset = freeLane(index);
    route.switched = true;
    route.corner = route.previousCorner = 0;
    route.target = cpu::targetPoint(points[point].position, points[route.next].position, route.offset, route.limit,
                                    0, bias);
}

void CpuField::redirect(unsigned index, const RacerPose& pose) {
    auto& opponent = field[index];
    if (!pose.state.routeTrigger) {
        opponent.redirected = false;
        return;
    }
    if (opponent.redirected) return;
    opponent.redirected = true;
    // An uncached area query, then a valid enemy point (255 is none) before any draw. The wheelie
    // and the blocked-route correction carry on.
    const int area = race::areaAt(areas, vec3(pose.state.position), 4, -1);
    if (area < 0) return;
    const std::uint8_t point = areas[std::size_t(area)].enemyPoint;
    if (point != 255 && point < points.size()) forceRoute(index, point);
}

void CpuField::addOffset(unsigned index, float amount) {
    if (!hasRoute()) return;
    auto& route = field.at(index).route;
    route.offset = cpu::clampOffset(static_cast<float>(double(route.offset) + amount), route.limit);
    route.target = cpu::targetPoint(points[route.current].position, points[route.next].position, route.offset,
                                    route.limit, route.corner, bias);
}

std::optional<Vec3> CpuField::correct(unsigned index, const RacerPose& pose, bool driving, bool reachedPoint) {
    auto& route = field[index].route;
    auto& c = field[index].correction;
    const Vec3 position = vec3(pose.state.position);
    if (c.request) {
        c.active = !c.active;
        c.request = false;
        c.slow = c.phase = c.timer = 0;
        c.amount = 0;
        route.radius = c.active ? 300 : 1000;
    }
    // Recent wall contact (0x8074576C): ten updates after the last touch.
    if (pose.state.wallContact) c.wall = 10;
    c.wall = c.wall ? c.wall - 1 : 0;
    const bool wall = c.wall > 0;
    // The slow count and position samples need status +8 bit 29 from the drive direction step
    // (0x8057A140), which a respawn leaves clear until the kart lands. Updates since a point count
    // on. A damage reaction (KartAction, status +8 bit 0) pauses all three (0x80744CEC, 0x80744DAC,
    // 0x80744EE4).
    const bool counting = driving && !pose.finishMs && !pose.respawning && !pose.damaged;
    const bool running = !pose.finishMs && !pose.damaged;
    if (stuck(c, position, counting, running, reachedPoint)) field[index].rescue = true;
    const Vec3 moved = position - c.last;
    c.last = position;
    if (!c.active) {
        if (std::sqrt(dot(moved, moved)) >= 8)
            c.slow = 0;
        else if (counting)
            c.slow += wall ? 3 : 1;
        if (c.slow > 90) c.request = true;
        c.slow = std::min(c.slow, 90u);
        return std::nullopt;
    }
    // A new point ends the correction.
    if (reachedPoint) c.request = true;
    route.offset = 0;
    route.target = cpu::targetPoint(points[route.current].position, points[route.next].position, 0, route.limit,
                                    route.corner, bias);
    // 0x8073CB7C: the amount moves the target back through the previous points.
    const std::array<Vec3, 4> back{route.target, points[route.previous].position, points[route.earlier[0]].position,
                                   points[route.earlier[1]].position};
    const unsigned step = std::min(static_cast<unsigned>(c.amount), 2u);
    const Vec3 target = back[step] + (back[step + 1] - back[step]) * (c.amount - static_cast<float>(step));
    if (c.phase == 0) {
        // A correction that never leaves phase 0 ends in a forced rescue.
        if (++c.timer > 600) field[index].rescue = true;
        c.amount += 0.01f;
        if (!wall) c.amount = std::trunc(c.amount), c.phase = 1;
        c.amount = std::clamp(c.amount, 0.f, c.timer < 120 ? 1.f : c.timer < 359 ? 2.f : 3.f);
    } else if (wall) {
        // A wall sends phase 1 or 2 back to phase 0, which first runs on the next update
        // (0x807453E0, 0x807454E0): the timer and amount hold on this one.
        c.phase = 0;
    } else if (c.phase == 1) {
        if (std::hypot(target.x - position.x, target.z - position.z) < 300) c.amount = 0, c.phase = 2;
    } else if (dot(cpu::normalise(target - position), cpu::normalise(vec3(pose.state.direction))) > 0.8f) {
        c.request = true;
    }
    return target;
}

bool CpuField::stuck(Correction& c, Vec3 position, bool counting, bool running, bool reachedPoint) {
    bool rescue = false;
    if (counting && ++c.age > 30) {
        const Vec3 moved = position - c.sample;
        c.shortSamples = std::sqrt(dot(moved, moved)) >= 200 ? 0 : c.shortSamples + 1;
        c.sample = position;
        c.age = 0;
        rescue = c.shortSamples >= 15;
    }
    if (reachedPoint)
        c.sincePoint = 0;
    else if (running && ++c.sincePoint > 1200)
        rescue = true;
    return rescue;
}

void CpuField::respawn(unsigned index, const Respawn& marker, Vec3 position) {
    auto& opponent = field.at(index);
    opponent.correction = {};
    opponent.correction.last = position;
    opponent.control.respawn();
    opponent.redirected = false;
    if (hasRoute() && marker.enemyPoint != 255 && marker.enemyPoint < points.size())
        forceRoute(index, marker.enemyPoint);
    opponent.items.respawn();
}

cpu::KartView CpuField::kartView(unsigned index, const RacerPose& pose) const {
    const auto& s = pose.state;
    return {bikes[index], s.drifting, pose.grounded, s.hopping, s.airStart, s.jumpPad, pose.damaged, s.driftSpeed,
            s.driftAngle};
}

void CpuField::decide(unsigned index, const RacerPose& pose) {
    const auto& r = field[index].route;
    const cpu::RouteView view{r.switched,
                              r.corner,
                              r.previousCorner,
                              points[r.current].drift,
                              points[r.previous].drift,
                              points[r.previous].setting,
                              r.distance};
    const auto kart = kartView(index, pose);
    // The action row follows the live place. Trick, wheelie, drift entry and release draw in this order.
    const auto& row = actions[std::clamp(pose.place, 1u, 12u) - 1];
    auto& control = field[index].control;
    control.requestTrick(kart, row, mirror, stream);
    control.requestWheelie(view, kart, row, manager.state() == cpu::RankManager::State::advantage, stream);
    control.prepare(view, kart, row, stream);
}

bool CpuField::throttle(unsigned index, unsigned gridTick) const {
    const int counter = int(gridTick) - int(port::cup::RaceTiming::countdownStart);
    return counter > throttleAfter[std::size_t(field.at(index).startBoost + 1)];
}

void CpuField::advance(const RaceFrame& previous, unsigned gridTick, std::span<course::DriverInput, count> opponents,
                       std::span<const cpu::ItemHolderView> holders) {
    if (gridTick < launchTick) return;
    const bool driving = gridTick >= firstInputTick;

    // AiHolder_update: the rank manager first, then each CPU in registration order. Updates
    // for gridTick 1 to 410 are skipped: the manager stays in Start without drawing there.
    std::array<cpu::RankCpu, count> standings{};
    for (unsigned i = 0; i < count; ++i) {
        const auto& pose = previous.racers[i + 1];
        standings[i] = {int(pose.place), pose.progress * meanLap, pose.lap, field[i].speedTarget};
    }
    const auto& player = previous.racers.front();
    const unsigned lapCount = previous.status.laps ? previous.status.laps : laps;
    manager.update(standings, {{int(player.place), player.progress * meanLap, player.lap, humanBaseSpeed}}, true,
                   lapCount, gridTick, stream);

    for (unsigned i = 0; i < count; ++i) {
        const auto& pose = previous.racers[i + 1];
        auto& opponent = field[i];
        opponent.rescue = false;
        // Its own lap, also for a respawn later in this update (803CB98C, 803CBB04).
        opponent.pathLap = paths.lap(pose.standing);
        std::optional<Vec3> correction;
        if (hasRoute()) {
            redirect(i, pose);
            // A kart bump moves the lateral offset before the route test (0x807264BC).
            if (pose.state.bumped) addOffset(i, cpu::bumpDelta(pose.state.bumpLateral));
            auto& r = opponent.route;
            // Decisions read the route as the previous update left it, then the route advances.
            if (driving) decide(i, pose);
            r.switched = false;
            const Vec3 position = vec3(pose.state.position);
            const bool reachedPoint = cpu::reached(r.target, points[r.previous].position, points[r.current].position,
                                                   points[r.next].position, r.mode, r.radius, position);
            if (reachedPoint) advanceRoute(i);
            const Vec3 away = r.target - position;
            r.distance = std::sqrt(dot(away, away));
            // A burnout holds the kart for its first 120 ticks without counting as blocked.
            const bool held = opponent.startBoost < 0 && gridTick < launchTick + 120;
            correction = correct(i, pose, driving && !held, reachedPoint);
        }
        // The item handler follows the route advance, before the next CPU's update.
        opponent.item = {};
        if (driving) {
            const std::array<unsigned, 1> humans{player.place};
            const auto& r = opponent.route;
            const cpu::ItemSituation situation{.place = pose.place,
                                               .racers = count + 1,
                                               .humans = humans,
                                               .cpuMode = mode,
                                               .frontGroup = manager.entry(i).group == 0,
                                               .correcting = opponent.correction.active,
                                               .pauseCountdown = (r.leftSetting3 & 0x80) != 0,
                                               .useHere = r.switched && r.leftSetting1 == 2,
                                               .shortcutMode = mode};
            opponent.item = opponent.items.update(i + 1 < holders.size() ? holders[i + 1] : cpu::ItemHolderView{},
                                                  situation, stream);
        }
        if (driving) {
            opponent.ramp = std::min(1.f, opponent.ramp + 0.0003f);
            if (pose.lap > 1) opponent.decay = std::max(0.f, opponent.decay - 0.0005f);
        }
        const auto& rank = manager.entry(i);
        cpu::SpeedInputs speed;
        speed.param = param;
        speed.weight = weight;
        speed.ramp = opponent.ramp;
        speed.decay = opponent.decay;
        speed.pulse = rank.pulse;
        speed.bonus = rank.bonus;
        speed.rank = rank.rank;
        speed.slot = rank.slot;
        speed.slotFraction = rank.fraction;
        speed.gap = rank.gap;
        speed.scale = speedScale;
        opponent.speedTarget = cpu::speedTarget(speed);
        opponent.speedCap = cpu::speedCap(speed);

        course::CpuInput command;
        if (driving && hasRoute()) command.target = position3(correction.value_or(opponent.route.target));
        // The first ordinary input sets the cap. GO itself limits at the base speed.
        if (driving) command.speedCap = opponent.speedCap;
        if (correction) {
            // 0x80743858: the cap follows the distance to the correction target, and the
            // heading step runs at twice the rate (0x80729B9C).
            const Vec3 away = *correction - vec3(pose.state.position);
            command.speedCap = std::clamp(0.01f * std::sqrt(dot(away, away)), 20.f, 40.f);
            command.rateScale = 2;
            command.correcting = true;
        }
        command.startBoost = launched ? 0 : opponent.startBoost;
        course::DriverInput& input = opponents[i];
        input = {};
        input.accelerate = driving || throttle(i, gridTick);
        if (driving && hasRoute()) {
            const auto drive = opponent.control.drive(kartView(i, pose));
            input.accelerate = drive.accelerate;
            input.brake = drive.brake;
            input.drift = drive.drift;
            input.steering = cpu::quantizeStick(drive.stick);
            // A bike's up and down requests on the ground raise and lower its wheelie.
            input.trick = drive.trick;
            command.visualStick = drive.visual;
            command.drifting = drive.driftHeading;
            command.turn = drive.turn;
        }
        input.racing = true;
        input.cpu = command;
    }
    launched = true;
}

}  // namespace native::race
