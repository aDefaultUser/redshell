#pragma once

// Course traffic: cars (ObjFlow 209 car_body), trucks (208 kart_truck) and bomb cars (222
// K_bomb_car) riding object routes, from the PAL StaticR functions cited beside them. The
// vehicles move once per object update, never in a draw or a pause, and take no numbers from
// the race's random stream.

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "course_extensions.hpp"
#include "route.hpp"
#include "suspension.hpp"

namespace native::course {
class CoursePhysics;
}

namespace native::race {

// RailLinearInterpolator (ctor 0x806EF9B4, start 0x806EFEAC, advance 0x806F0050) and
// RailSmoothInterpolator (ctor 0x806ED57C, start 0x806EE924, advance 0x806EEBEC) over one
// object route. A smooth route is a chain of cubic Bezier segments whose controls lie a tenth
// of the neighbouring chord from each point; motion along it is reparameterised by ten chord
// lengths per segment. Cyclic routes wrap; the others turn back at each end. A repeated point
// makes a zero chord, which the original divides by; here the follower waits on it for one
// update and keeps its last heading.
class RailFollower {
public:
    struct Sample {
        Vec3 position, direction;
    };

    // speed is the interpolator's base speed, which generic objects take from their first
    // setting. The route needs at least two points.
    RailFollower(const ObjectRoute&, float speed);
    // vf 0x10 at fraction zero. point must be a valid index.
    void start(unsigned point);
    void setSpeed(float speed);
    // One update: 0 while on a segment, 1 on passing a point, 2 on reaching an end.
    int advance();
    Vec3 position() const { return at; }
    Vec3 direction() const { return heading; }
    int current() const { return cur; }
    int next() const { return following; }
    bool forward() const { return ahead; }
    float fraction() const { return t; }
    float baseSpeed() const { return base; }
    // vf 0x24: the route position this far behind, measured along the chords back from here.
    // Moving backwards it reports the route's first segment, as the original does.
    Sample behind(float distance) const;
    // The arc length travelled within the route, for blast ranges.
    float travelled() const;
    float length() const { return total; }
    unsigned points() const { return unsigned(route.size()); }
    std::uint16_t flag(int point) const;  // POTI point +0xe

private:
    struct Point {
        Vec3 position;
        std::uint16_t setting1, setting2;
    };
    struct Segment {
        Vec3 p0, c1, c2, p3;  // smooth
        Vec3 direction;       // linear
        float length{}, inverse{};
    };
    std::vector<Point> route;
    std::vector<Segment> segments;
    std::vector<float> estimates;  // ten cumulative chord fractions per smooth segment
    bool smooth{}, pingPong{};
    float base{}, total{};

    int cur{}, following{};
    bool ahead{true}, ended{};
    float t{}, speed{}, step{};
    Vec3 at{}, heading{}, chord{};

    int count() const { return int(route.size()); }
    float linearStep() const;
    Vec3 bezier(const Segment&, float u) const;
    Vec3 tangent(const Segment&, float u) const;
    float reparameterise(float u) const;
    const Segment& stepSegment() const;
    void linearTransition();
    void smoothTransition();
    bool atEnd() const;
    void turnAtEnd();
};

enum class TrafficKind : std::uint8_t { car, truck, bomb };

// What the renderer and the scene's frame see of one vehicle after an update.
struct TrafficView {
    std::uint16_t row{};  // GOBJ index in the course route
    TrafficKind kind{};
    std::uint8_t variant{};  // appearance: 0 to 2 for cars and trucks, 255 for an invalid one
    Vec3 position{};
    Vec3 forward{0, 0, 1}, up{0, 1, 0};
    Vec3 scale{1, 1, 1};
    bool visible{true};
    float blast{};  // radius of a bomb car's explosion, zero otherwise
};

// A racer as an object update's kart checks see it, and the hit table column (0 normal, 1 star,
// 2 mega, 3 bullet).
struct TrafficRacer {
    // The vehicle hull at its size, from the start of the tick: the narrow contact tests it.
    course::Transform3 pose{};
    unsigned vehicle{};
    float scale{1};
    // KartDynamics position (+0x68, read by 0x8059020C) when the checks run. The broad search and
    // the side swipe cone read it.
    Vec3 position{};
    // KartGeometry::radius (0x805B883C) before scale: the largest reach along an axis of the
    // enabled BSP body spheres.
    float radius{};
    // KartMove+0x38, the smoothed up of this update, which a side swipe's knock lies across.
    Vec3 up{0, 1, 0};
    unsigned column{};
    bool active{};
};

// A reaction a vehicle gives a racer (handler 806D7328). action is the KartAction the kart
// handlers at 0x808B5524 start: 14 for a crush, 7 for a bomb blast, 1 for a late blast and 5 for
// a side swipe. Reactions without one, 8 (a Mega kart against a truck) and 29 (on the roof),
// report -1 and leave the kart's own response to the caller.
struct TrafficHit {
    unsigned racer{};
    int action{-1};
    int reaction{};
    std::uint16_t row{};
    // The contact direction from the vehicle to the kart (unit length; the original's depth is
    // not ported) as the handler leaves it: cleared for bomb cars and for car and truck
    // reactions that do not knock the vehicle away.
    Vec3 push{};
    // A side swipe's knock direction (knockDirection of the push, the vehicle's +0x168 speed
    // that its collision passes (806D7BF8), and the racer's up); zero for the other actions.
    Vec3 knock{};
};

// What the race decides when it loads the course.
struct TrafficRules {
    // Every Time Trial, Watch and Challenge included, leaves the bomb cars out (80826E8C). Cars
    // and trucks stay, and other modes keep bomb cars with or without items.
    bool timeTrial{};
    // The highway manager: 200 updates of immunity after a hit and blasts throwing nearby
    // traffic. Without it every touch reacts. See Traffic::highwayManager.
    bool manager{};
};

class Traffic {
public:
    static constexpr std::uint16_t carId = 209, truckId = 208, bombId = 222;
    static bool covers(std::uint16_t objectId);
    // Present in a one player race (GOBJ presence bit 0). Other player counts would test their own bit.
    static bool present(const CourseObject&);
    // Whether the loaded course runs the highway manager: on PAL course slot 10 (806D6864), and
    // on Retro Rewind when the course archive has both K_car_body.brres and K_truck.brres (803E23D4).
    static bool highwayManager(bool retro, unsigned courseId, bool hasCarBody, bool hasTruck);

    // objFlow is the course's ObjFlow.bin, hitKart and hitKartObj Common's GeoHitTableKart.bin
    // and GeoHitTableKartObj.bin. Without the tables vehicles move but react to nothing. A
    // placement whose route or starting point does not exist is left out and reported.
    // course gives bomb cars the floor normals of their route points; without it they stay level.
    Traffic(const CourseRoute&, std::span<const std::uint8_t> objFlow, std::span<const std::uint8_t> hitKart,
            std::span<const std::uint8_t> hitKartObj, TrafficRules rules = {},
            const course::CoursePhysics* course = nullptr);

    // One object update (806D6ECC for each vehicle, then the manager 806D345C).
    void advance();
    // The kart object checks of this tick (0x8082AB04 with the handler 806D7328), after
    // advance(). Each active racer tests every vehicle its object presence lets it collide
    // with; immunity and vehicle reactions update.
    std::vector<TrafficHit> contacts(std::span<const TrafficRacer> racers, const course::ObjectPresence& presence = {});

    std::vector<TrafficView> view() const;
    std::size_t size() const { return vehicles.size(); }
    // Placements left out, as "row N: reason".
    const std::vector<std::string>& diagnostics() const { return notes; }

private:
    struct Shapes {
        std::uint16_t kind{};  // ObjFlow +0x6a: 1 sphere, 3 box
        std::array<float, 3> size{};
    };
    struct Vehicle {
        TrafficKind kind{};
        std::uint16_t row{}, objectId{}, dummyId{};
        std::uint8_t variant{};
        float swipeCosine{};  // +0x224 in degrees, as a cosine
        Vec3 scale{1, 1, 1}, baseScale{1, 1, 1};
        float slow{}, fast{};
        RailFollower rail;
        unsigned route{};
        int state{}, pending{-1};  // 0 cruise, 1 speed up, 2 slow down
        float speed{};             // +0x174
        // forward (+0x184) starts at zero and is smoothed from there; poses before the first
        // update face along the route.
        Vec3 position{}, forward{}, up{0, 1, 0};
        Vec3 velocity{};  // +0x168
        // Knocked away by a star, mega or bullet kart, or a nearby blast (806D827C).
        bool knocked{};
        unsigned frame{};
        float lift{}, hopRate{}, hopTime{};
        // A bomb car's explosion (806D7F58, 806D8B5C).
        bool exploding{}, hidden{}, burst{};
        float blast{};
        unsigned shownAt{};
        Vec3 blastAt{};
        std::array<bool, 12> touched{};

        Vehicle(const ObjectRoute& path, float base) : rail(path, base) {}
    };
    std::vector<Vehicle> vehicles;
    std::vector<std::vector<Vec3>> normals;  // per route, floor normals for bomb cars
    std::array<Shapes, 3> shapes{};
    struct Table {
        std::vector<std::array<std::int16_t, 4>> rows;
        std::vector<std::int16_t> map;
        std::array<std::int16_t, 4> row(std::uint16_t objectId) const;
    };
    Table kartTable, kartObjTable;
    std::array<int, 12> immunity{};  // manager +0x120, 600 at the start
    bool managed{};
    std::vector<std::string> notes;

    void updateState(Vehicle&);
    void pose(Vehicle&);
    void fly(Vehicle&);
    void explodeStep(Vehicle&);
    void knock(Vehicle&);
    void explode(Vehicle&);
    void blastOthers();
    static bool reaches(const Vehicle&, const TrafficRacer&);
    bool touches(const Vehicle&, const TrafficRacer&, Vec3& push, bool& capsuleOnly) const;
    course::Transform3 transform(const Vehicle&) const;
};

}  // namespace native::race
