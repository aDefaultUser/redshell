#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "course_physics.hpp"
#include "floor_contacts.hpp"
#include "route.hpp"

namespace native::course {

// The WaterFlag bits of a contact from its deepest type 11 face. A negative variant means none.
std::uint8_t waterFlags(int variant);

// The course's current areas (KMP AREA type 3) and their POTI routes, with the shapes and the
// priority order the course map builds at load (0x80515E50, 0x80515F8C).
class WaterCourse {
public:
    // courseId is the race configuration's course (RaceConfig +0xB68).
    WaterCourse(const race::CourseRoute&, unsigned courseId);
    bool empty() const { return !currents; }
    // CourseMap 0x80516808 for type 3: keep the last area while it still contains the position,
    // otherwise take the first match by priority. -1 when outside every current area.
    int find(Position3 position, int last) const;
    // The POTI route of an area, null without one.
    const race::ObjectRoute* route(int area) const;
    float cap(int area) const { return float(areas[unsigned(area)].cap); }
    // 0x80597D4C: on course 15 an additive current decays by 0.3 per airborne update.
    bool slowAdditiveAir() const { return slowAir; }

private:
    struct Area {
        bool valid{}, cylinder{};
        std::uint8_t type{}, priority{};
        Position3 position{}, right{}, up{}, forward{};
        float halfWidth{}, height{}, halfDepth{}, bound{};  // the box, or radius, top and depth
        float radiusSquared{}, depthRatio{};                // cylinders only
        std::int16_t cap{};
        int route{-1};
        bool contains(Position3) const;
    };
    std::vector<Area> areas;
    std::vector<unsigned> byPriority;
    std::vector<race::ObjectRoute> routes;
    unsigned currents{};
    bool slowAir{};
};

// One kart's water current. The persistent velocity (KartPhysics +0x90) is kept apart from the
// one the dynamics integrate (dynamics +0xC8, RigidBody::water): the sticky road probe before
// dynamics may project the latter onto a course face, and this update overwrites it again.
class WaterCurrent {
public:
    // A new race: no area, no segment and no velocity.
    void reset();
    // KartPhysics::reset on a respawn clears the velocity and the status bits it follows.
    void clearVelocity();
    // KartCollideArea 0x80594134, after the controls and before dynamics, from the body position
    // at that point: select the area, then run the route scan and the segment tracker.
    void updateArea(const WaterCourse&, Position3 position);
    // 0x80597D4C at the end of the update, after the contacts are counted. A floorless update leaves
    // the status bits alone. smoothedUp is
    // KartMove +0x38. detached stands for status +8 bit 26 (a CPU route correction) or +0xC bit 27,
    // which only let the current decay. Writes the dynamics vector the next update integrates.
    void apply(const WaterCourse&, const FloorContacts&, Position3 smoothedUp, bool detached, Position3& dynamic);
    // Replays one recorded update: the persistent velocity and status bits it started from.
    void restore(Position3 velocity, bool additiveBit, bool verticalBit) {
        persistent = velocity;
        additive = additiveBit;
        vertical = verticalBit;
    }
    Position3 velocity() const { return persistent; }
    bool additiveCurrent() const { return additive; }
    bool verticalCurrent() const { return vertical; }
    int area() const { return currentArea; }
    int segment() const { return currentSegment; }
    Position3 direction() const { return flow; }

private:
    struct Hit {
        int segment;
        Position3 start, along;
    };
    std::optional<Hit> test(int from, int offset, Position3 position) const;
    void accept(const Hit&, Position3 position);
    void setDirection(int segment);

    const race::ObjectRoute* route{};
    int currentArea{-1}, currentSegment{-1}, computedSegment{-1};
    int scanSegment{}, trackedSegment{};  // the two route helpers' counters (+0x10 of each)
    float best{-1}, speed{}, limit{};
    Position3 flow{}, persistent{};
    bool additive{}, vertical{};  // status +0xC bits 21 and 9
};

}  // namespace native::course
