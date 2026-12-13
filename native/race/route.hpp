#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "types.hpp"

namespace native::race {

struct StartPoint {
    Vec3 position, rotation;  // Euler angles in degrees
    std::int16_t player;      // -1 for the race grid
    std::uint8_t enemyPoint = 0;
};

struct RoutePoint {
    Vec3 position;
    float scale;
    std::uint16_t setting1;
    std::uint8_t setting2, setting3;
};

struct RouteGroup {
    std::uint8_t start, count;
    std::array<std::uint8_t, 6> previous, next;  // group indices, 255 for unused slots
    std::uint16_t setting;
};

struct Checkpoint {
    Vec2 left, right;
    std::uint8_t respawn, key;    // key 0 is the finish line, 255 is a regular gate
    std::uint8_t previous, next;  // 255 at group boundaries
};

struct Respawn {
    Vec3 position, rotation;
    std::uint16_t id;
    std::int16_t range;
    std::uint8_t enemyPoint = 0, itemPoint = 0;
};

struct CourseObject {
    std::uint16_t id, reference;
    Vec3 position, rotation, scale;
    std::uint16_t route;
    std::array<std::uint16_t, 8> settings;
    std::uint16_t presence;
};

struct ObjectPoint {
    Vec3 position;
    std::uint16_t setting1, setting2;
};

struct ObjectRoute {
    bool smooth, cyclic;  // cyclic routes loop, others reverse at each end
    std::vector<ObjectPoint> points;
};

struct CourseArea {
    std::uint8_t shape, type, camera, priority;
    Vec3 position, rotation, scale;
    std::uint16_t setting1, setting2;
    std::uint8_t route, enemyPoint;

    bool contains(Vec3 position) const;
};

struct CourseCamera {
    std::uint8_t type, next, shake, route;
    std::uint16_t speed, zoomSpeed, targetSpeed;
    std::uint8_t start, movie;
    Vec3 position, rotation;
    float zoomStart, zoomEnd;
    Vec3 targetStart, targetEnd;
    float duration;
};

struct CourseMarker {
    Vec3 position, rotation;
    std::uint16_t id;
    std::int16_t setting;
};

struct StageInfo {
    std::uint8_t laps = 3, pole = 0, spacing = 0, flare = 0;
    std::uint32_t flareColor = 0;
    float speedFactor = 1;
    std::uint8_t flareAlpha = 75;
};

struct CourseRoute {
    std::vector<StartPoint> starts;
    std::vector<RoutePoint> enemyPoints, itemPoints;
    std::vector<RouteGroup> enemyGroups, itemGroups, checkpointGroups;
    std::vector<Checkpoint> checkpoints;
    // Retro Rewind music flags, one per checkpoint, when the CKPT section marks them
    // with extra word 0x5252. Empty otherwise.
    std::vector<std::uint8_t> checkpointMusic;
    std::vector<Respawn> respawns;
    std::vector<CourseObject> objects;
    std::vector<ObjectRoute> objectRoutes;
    StageInfo stage;
    std::vector<CourseArea> areas;
    std::vector<CourseCamera> cameras;
    std::uint8_t openingCamera = 255, selectionCamera = 255;
    std::vector<CourseMarker> cannons, missions;

    // Keep an active area until exited, then choose the highest priority match.
    int areaAt(Vec3 position, std::uint8_t type, int active = -1) const;
};

// CourseRoute::areaAt over a copy of the areas.
int areaAt(std::span<const CourseArea> areas, Vec3 position, std::uint8_t type, int active = -1);

// Retro Rewind's check of the fall area (type 10) the course map found (803CBB60), against the
// racer's checkpoint and last key checkpoint (RaceManager::Player +0xA and +0x27). Route 1 wants
// the key equal to setting 2 for setting 1 = 0, different for setting 1 = 1, and nothing else.
// Route 255 with either setting nonzero wants a checkpoint from setting 1 up to but not including
// setting 2, wrapping when setting 2 is lower. Every other area applies.
bool fallAreaApplies(const CourseArea& area, std::uint16_t checkpoint, std::uint8_t key);

CourseRoute readRoute(std::span<const std::uint8_t> data);
// Slot indices start at zero.
StartPoint gridStart(const CourseRoute& route, unsigned slot, unsigned count);

}  // namespace native::race
