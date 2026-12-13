#pragma once

#include <optional>
#include <span>
#include <vector>

#include "route.hpp"

namespace native::race {

// One launch profile: travel speed per tick, arc height, the distance before the
// destination where speed starts to blend, and the final speed (zero or less keeps
// the kart's base speed).
struct CannonProfile {
    float speed, arcHeight, decelerationDistance, endSpeed;
};

// Cannon markers (CNPT) for one course and the rules that apply to them.
class CannonCourse {
public:
    CannonCourse() = default;
    // Retro Rewind reads optional profiles from the course archive's course.lex and
    // slows the flight at 175cc and above. The disc build ignores both.
    CannonCourse(const CourseRoute& route, std::span<const std::uint8_t> lex, bool retro, unsigned cc);

    std::size_t size() const { return markers.size(); }
    const CourseMarker& marker(unsigned index) const { return markers.at(index); }
    // No profile for a missing marker or an unknown setting. Such triggers never launch.
    std::optional<CannonProfile> profile(unsigned index) const;
    float exitSpeedFactor() const { return exitFactor; }

private:
    std::vector<CourseMarker> markers;
    std::vector<CannonProfile> custom;
    float exitFactor = 1;
};

// Read the CANN section of a LE-X file. Malformed or absent data gives no profiles.
std::vector<CannonProfile> readCannonProfiles(std::span<const std::uint8_t> lex);

struct CannonStep {
    Vec3 position{};
    Vec3 aim{};          // unit vector toward the remaining destination, for the body heading
    float speed{};       // kart speed during the flight and at exit
    bool finished{};     // the flight ended this tick and position is unchanged
};

// The scripted flight from a cannon trigger to its marker. The kart keeps its
// lateral offset across the marker's forward axis.
class CannonFlight {
public:
    // The index comes from the trigger's KCL variant, not the marker's ID.
    bool start(const CannonCourse& course, unsigned index, Vec3 position, float baseSpeed);
    bool active() const { return flying; }
    // Launch direction, which also serves as the kart's movement direction.
    Vec3 direction() const { return launch; }
    // Upward axis perpendicular to the launch direction, along which the arc rises.
    Vec3 arcAxis() const { return arcUp; }
    CannonStep step();

private:
    Vec3 destination(Vec3 position) const;
    CourseMarker marker{};
    CannonProfile shape{};
    Vec3 origin{}, lateral{}, launch{}, arcUp{}, travel{}, position{};
    float distance{}, baseSpeed{}, exitSpeed{}, speed{};
    bool flying = false;
};

}  // namespace native::race
