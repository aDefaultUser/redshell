#include "laps.hpp"

#include <algorithm>
#include <cmath>
#include <limits>


namespace native::race {
namespace {

Vec2 difference(Vec2 a, Vec2 b) { return {a.x - b.x, a.z - b.z}; }
float along(Vec2 v, Vec2 normal) { return normal.x * v.x + normal.z * v.z; }

Vec2 unit(Vec2 v) {
    const float square = along(v, v);
    if (square <= std::numeric_limits<float>::epsilon()) return v;
    const float scale = 1 / std::sqrt(square);
    return {v.x * scale, v.z * scale};
}

constexpr float frameMilliseconds = 1000.f / 59.94f;

int milliseconds(std::uint32_t frames, int offset = 0) {
    // The race timer truncates a single-precision product before adding the
    // fractional-frame crossing offset. The overflow display is 99:59.999.
    const float time = static_cast<float>(frames) * frameMilliseconds;
    if (time >= 29'999'996.f) return 5'999'999;
    return static_cast<int>(time) + offset;
}

// Find the first millisecond on the far side of the finish line.
int crossingTime(Vec3 from, Vec3 to, Vec2 center, Vec2 normal) {
    const Vec2 step{(to.x - from.x) * (1 / frameMilliseconds), (to.z - from.z) * (1 / frameMilliseconds)};
    Vec2 offset{from.x - center.x, from.z - center.z};
    for (int ms = 1;; ++ms) {
        offset.x += step.x;
        offset.z += step.z;
        if (ms >= frameMilliseconds || along(offset, normal) >= 0) return ms;
    }
}

}  // namespace

LapTracker::LapTracker(const CourseRoute& route, bool retro) : checkHeading_(route.stage.laps != 0) {
    const auto laps = route.stage.laps;
    splits_.resize(retro && laps >= 1 && laps <= 13 ? laps : 3);
    const auto& groups = route.checkpointGroups;
    if (groups.empty() || route.checkpoints.empty()) {
        reset({});
        return;
    }

    // The first depth-first visit sets the group's order, including at merges.
    std::vector<int> order(groups.size(), -1);
    auto number = [&](auto& visit, unsigned group, int depth) -> void {
        if (group >= groups.size() || order[group] >= 0) return;
        order[group] = depth;
        for (const auto next : groups[group].next)
            if (next != 255) visit(visit, next, depth + 1);
    };
    number(number, 0, 0);
    const float scale = 1.f / (1 + *std::max_element(order.begin(), order.end()));
    gates_.resize(route.checkpoints.size());
    visited_.resize(gates_.size());
    for (std::size_t i = 0; i < gates_.size(); ++i) {
        const auto& source = route.checkpoints[i];
        auto& gate = gates_[i];
        gate.left = source.left;
        gate.right = source.right;
        gate.normal = unit({source.right.z - source.left.z, source.left.x - source.right.x});
        gate.key = static_cast<std::int8_t>(source.key);
        gate.respawn = source.respawn < route.respawns.size() ? static_cast<std::int8_t>(source.respawn) : -1;
        finalKey_ = std::max(finalKey_, gate.key);
        const auto group = std::find_if(groups.begin(), groups.end(), [i](const RouteGroup& g) {
            return g.start <= i && i < std::size_t{g.start} + g.count;
        });
        if (group == groups.end()) continue;
        gate.path = {scale, 1.f / group->count, static_cast<std::int8_t>(order[group - groups.begin()]), group->start};

        auto connect = [&](auto& edges, unsigned direct, bool forward) {
            if (direct != 255) {
                if (direct < gates_.size()) edges.push_back(static_cast<Index>(direct));
                return;
            }
            for (const auto link : forward ? group->next : group->previous) {
                if (link == 255 || link >= groups.size() || !groups[link].count) continue;
                const auto& target = groups[link];
                const unsigned id = forward ? target.start : target.start + target.count - 1;
                if (id < gates_.size() && std::find(edges.begin(), edges.end(), id) == edges.end())
                    edges.push_back(static_cast<Index>(id));
            }
        };
        connect(gate.previous, source.previous, false);
        connect(gate.next, source.next, true);
    }
    reset(route.starts.empty() ? Vec3{} : route.starts.front().position);
}

struct LapTracker::Search {
    const std::vector<Gate>& gates;
    std::vector<std::uint8_t>& visited;
    Vec2 point;
    bool wide;
    Location result{};

    enum class Sector { inside, outside, beyond };

    // Gate endpoints form the two side planes. Measure progress relative to
    // both gate normals so that angled and branched sectors meet at the line.
    Sector test(Index id) {
        if (visited[id]) return Sector::outside;
        visited[id] = 1;
        const auto& gate = gates[id];
        const Vec2 right = difference(point, gate.right);
        auto sector = Sector::outside;
        for (const auto next : gate.next) {
            const auto& end = gates[next];
            const Vec2 left = difference(point, end.left);
            const Vec2 leftEdge = difference(end.left, gate.left);
            const Vec2 rightEdge = difference(end.right, gate.right);
            if (leftEdge.x * left.z - leftEdge.z * left.x < 0 || rightEdge.z * right.x - rightEdge.x * right.z < 0)
                continue;
            const float startDistance = along(right, gate.normal);
            const float endDistance = along(left, end.normal);
            result.fraction = startDistance / (startDistance - endDistance);
            if (result.fraction >= 0 && result.fraction <= 1) return Sector::inside;
            sector = Sector::beyond;
        }
        return sector;
    }

    const auto& links(Index id, bool forward) const { return forward ? gates[id].next : gates[id].previous; }

    bool visit(Index id, bool forward, int depth, bool passed = false) {
        if (depth > (wide ? 12 : 6)) return false;
        const auto sector = test(id);
        if (sector == Sector::inside) {
            result.id = id;
            return true;
        }
        if (passed && sector == Sector::beyond && (forward ? result.fraction < 0 : result.fraction > 1)) {
            result = {id, forward ? 0.f : 1.f};
            return true;
        }
        if ((depth < 0 || !wide) && gates[id].key >= 0) return false;
        // Real checkpoint networks contain loops. Don't recurse indefinitely
        // through a malformed branch with no key checkpoint.
        const std::uint8_t direction = forward ? 2 : 4;
        if (visited[id] & direction) return false;
        visited[id] |= direction;
        const int nextDepth = depth < 0 ? -1 : depth + 1;
        const bool beyond = sector == Sector::beyond && (forward ? result.fraction > 1 : result.fraction < 0);
        for (auto next : links(id, forward))
            if (visit(next, forward, nextDepth, beyond)) return true;
        for (auto other : links(id, !forward))
            if (!visited[other] && visit(other, !forward, nextDepth, beyond)) return true;
        visited[id] &= ~direction;
        return false;
    }

    bool adjacent(Index start, bool forward, int depth = 1) {
        for (auto next : links(start, forward))
            if (visit(next, forward, depth)) return true;
        return false;
    }

    bool siblings(Index start, bool forward) {
        for (auto next : links(start, forward))
            for (auto other : links(next, !forward))
                if (other != start && visit(other, !forward, 1)) return true;
        return false;
    }

    Location find(Index start) {
        const auto sector = test(start);
        if (sector == Sector::inside) return {start, result.fraction};
        const bool forward = sector == Sector::outside || result.fraction > 0.5f;
        if (sector == Sector::beyond && adjacent(start, forward)) return result;
        if (siblings(start, forward) || siblings(start, !forward)) return result;
        if (sector == Sector::outside && adjacent(start, true)) return result;
        if (adjacent(start, !forward)) return result;
        if (adjacent(start, true, -1) || adjacent(start, false, -1)) return result;
        if (wide) {
            for (std::size_t i = 0; i < gates.size(); ++i)
                if (test(static_cast<Index>(i)) == Sector::inside) return {static_cast<int>(i), result.fraction};
        }
        return {};
    }
};

LapTracker::Location LapTracker::locate(Vec3 position, bool wide) {
    if (gates_.empty()) return {};
    std::fill(visited_.begin(), visited_.end(), 0);
    Search search{gates_, visited_, {position.x, position.z}, wide};
    return search.find(state_.checkpoint);
}

void LapTracker::reset(Vec3 position) {
    std::fill(splits_.begin(), splits_.end(), 0);
    frames_ = 0;
    completion_ = 0;
    displayedLap_ = 1;
    state_ = {0, 0, -1, finalKey_, finalKey_, 0.999999f, false};
    place(position, true);
}

void LapTracker::relocate(Vec3 position) {
    if (!finished()) place(position, false);
}

void LapTracker::place(Vec3 position, bool initial) {
    wrongWay_ = false;
    entered_ = -1;
    previous_ = position;
    const auto found = locate(position, true);
    if (found.id < 0) return;
    const auto& gate = gates_[found.id];
    state_.checkpoint = static_cast<Index>(found.id);
    if (initial) {
        // The grid search assigns the checkpoint before the first transition.
        // Its initial position just below 1 lets a start past the line wrap.
        const auto here = gate.passage(state_.checkpoint);
        port::checkpoint::Crossing crossing{state_, here, here, finalKey_};
        crossing.update(gate.path, found.fraction, false, [&](auto&) { endLap(position); });
    } else {
        if (gate.respawn >= 0) state_.respawn = gate.respawn;
        state_.position = gate.path.progress(state_.checkpoint, found.fraction, state_.position).position;
    }
    measure(found);
}

void LapTracker::measure(Location found) {
    const auto& path = gates_[found.id].path;
    const auto section = path.progress(state_.checkpoint, 0, 0);
    const auto lap = static_cast<std::int16_t>(state_.lap);
    const float step = port::checkpoint::spacing(path.interval, path.scale);
    const float distance = lap + (section.checkpointStart + step * found.fraction);
    const float current = std::min(distance, lap + 0.99999f);
    completion_ = finished() ? static_cast<float>(totalLaps() + 1) : current;
}

void LapTracker::endLap(Vec3 position) {
    state_.highestKey = 0;
    ++state_.lap;
    if (static_cast<std::int16_t>(state_.lap) <= displayedLap_) return;
    const auto& gate = gates_[state_.checkpoint];
    const Vec2 center{(gate.left.x + gate.right.x) * 0.5f, (gate.left.z + gate.right.z) * 0.5f};
    splits_[displayedLap_ - 1] = milliseconds(frames_, crossingTime(previous_, position, center, gate.normal));
    if (displayedLap_ == totalLaps()) {
        state_.finished = true;
        wrongWay_ = false;
    } else {
        ++displayedLap_;
    }
}

void LapTracker::update(Vec3 position) { update(position, position - previous_); }

void LapTracker::update(Vec3 position, Vec3 forward) {
    entered_ = -1;
    if (finished()) return;
    const auto found = locate(position, false);
    if (found.id >= 0) {
        const auto& gate = gates_[found.id];
        if (found.id != state_.checkpoint) {
            if (gates_[state_.checkpoint].passage(state_.checkpoint).leadsTo(static_cast<Index>(found.id)))
                entered_ = found.id;
            port::checkpoint::Crossing crossing{state_, gates_[state_.checkpoint].passage(state_.checkpoint),
                                                gate.passage(static_cast<Index>(found.id)), finalKey_};
            crossing.update(gate.path, found.fraction, false, [&](auto&) { endLap(position); });
        }
        measure(found);
        if (!finished() && checkHeading_ && (forward.x != 0 || forward.z != 0)) {
            const auto direction = unit({forward.x, forward.z});
            const auto normal = gate.normal;
            wrongWay_ = along(direction, normal) <= -0.5f;
        }
    }
    previous_ = position;
    ++frames_;
}

void LapTracker::hold() {
    entered_ = -1;
    if (!finished()) ++frames_;
}

int LapTracker::elapsedMs() const { return finished() ? splits_.back() : milliseconds(frames_); }

int LapTracker::lapTimeMs(int lap) const {
    if (lap < 1 || lap > totalLaps() || !splits_[lap - 1]) return 0;
    return splits_[lap - 1] - (lap == 1 ? 0 : splits_[lap - 2]);
}

}  // namespace native::race
