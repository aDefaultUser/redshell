#pragma once

#include <cstdint>
#include <vector>

#include "checkpoint.hpp"
#include "route.hpp"

namespace native::race {

class LapTracker {
public:
    explicit LapTracker(const CourseRoute& route, bool retro = false);
    void reset(Vec3 position);
    void relocate(Vec3 position);

    // One call per active 59.94 Hz race frame. Without a facing vector, use movement.
    void update(Vec3 position);
    void update(Vec3 position, Vec3 forward);
    // A falling kart's frame: the clock runs while checkpoint and completion hold until relocate().
    void hold();

    int lap() const { return displayedLap_; }
    // RaceManager::Player +0x24: zero before the first crossing, lowered by a reverse crossing.
    std::uint16_t currentLap() const { return state_.lap; }
    int totalLaps() const { return static_cast<int>(splits_.size()); }
    int checkpoint() const { return gates_.empty() ? -1 : state_.checkpoint; }
    // RaceManager::Player +0x27 as a byte: the last key checkpoint crossed, not the lap or the
    // highest key. The course's last key until the first crossing.
    std::uint8_t currentKey() const { return static_cast<std::uint8_t>(state_.currentKey); }
    int respawn() const { return state_.respawn; }
    // The gate entered on the last update through a forward link of the previous one, or -1.
    // A recovery or a jump to an unlinked gate is not a forward crossing.
    int entered() const { return entered_; }
    // Rank and CPU gaps use one-based course completion. The starting grid
    // has distinct values below 1, before anyone crosses the start line.
    float completion() const { return completion_; }
    float progress() const { return completion_ > 1 ? completion_ - 1 : 0; }
    bool finished() const { return state_.finished; }
    bool wrongWay() const { return wrongWay_; }
    int elapsedMs() const;
    int lapTimeMs(int lap) const;  // one-based, zero until completed

private:
    using Index = std::uint16_t;
    struct Gate {
        Vec2 left, right, normal;
        std::int8_t key, respawn;
        port::checkpoint::Path path;
        std::vector<Index> previous, next;
        port::checkpoint::Gate passage(Index id) const { return {id, key, respawn, next}; }
    };
    struct Location {
        int id = -1;
        float fraction = 0;
    };
    struct Search;
    Location locate(Vec3 position, bool wide);
    void place(Vec3 position, bool initial);
    void measure(Location found);
    void endLap(Vec3 position);

    std::vector<Gate> gates_;
    std::vector<std::uint8_t> visited_;
    std::vector<int> splits_;
    port::checkpoint::State state_{};
    Vec3 previous_{};
    std::int8_t finalKey_ = -1;
    bool checkHeading_ = false;
    bool wrongWay_ = false;
    int displayedLap_ = 1;
    int entered_ = -1;
    std::uint32_t frames_ = 0;
    float completion_ = 0;
};

}  // namespace native::race
