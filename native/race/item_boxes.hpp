#pragma once

// Item box objects: the stationary box (ObjFlow 101) and the specialized kinds 118, 201, 212,
// 213 and 238 with their route motion, from the supplied course layouts and the PAL StaticR
// functions cited below. Pickups, draws and the roulette stay in race_items.hpp.

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <vector>

#include "course_extensions.hpp"
#include "route.hpp"

namespace native::race {

struct ItemBoxView {
    bool visible{true};
    float scale{.9f}, lift{};  // uniform model scale and vertical offset
    Vec3 center{};             // the collision center the model is drawn at
    bool jumped{};             // restarted on its route this update: no blending into this view
};

// ObjItemBox (0x808285B0, 0x80828860). After a hit the box is hidden for its delay, returns
// on the update that finds the old counter equal to the delay, is drawn from the next one and
// collides again from its tenth. A carried box (212, 213) is drawn and collides only while its
// route shows it.
struct ItemBox {
    static constexpr unsigned settled = 19;  // the return animation covers counters 1 to 18
    // Route motion of launched boxes: stopped and hidden, shown and moving, or hidden and moving.
    enum class Carried : std::uint8_t { no, stopped, shown, hidden };

    Vec3 center;           // marker raised by 180 plus the signed seventh setting, or its route position
    float radius{193.5f};  // ObjFlow sphere radius at the settled scale 0.9
    unsigned delay{150};
    bool fast{};                         // settings[5] 2 to 4: a 45 frame roulette without early stops
    std::uint16_t humanRow{}, cpuRow{};  // 0 or 255 by place, 1 to 16 special rows
    bool active{true};
    unsigned counter{settled};
    std::uint16_t id{101};   // the object that placed it
    std::uint16_t row{course::ObjectPresence::noRow};  // its GOBJ row, for per-racer presence
    Carried carried{Carried::no};
    bool travels{};          // a hit leaves it moving hidden (213) instead of stopping it (212)
    bool drawn{}, solid{};   // what the carried box's update showed and enabled
    bool jumped{};

    static ItemBox place(const CourseObject&, float flowRadius);
    void update();
    bool collidable() const { return carried == Carried::no ? active && counter >= 10 : solid; }
    void hit();
    ItemBoxView view() const;
};

// RailLinearInterpolator (0x806EFEAC init, 0x806F0050 advance, 0x806EFFF4 speed) and
// RailSmoothInterpolator (0x806EE924, 0x806EEBEC, 0x806EEB94) over one object route (POTI),
// with the rail data of 0x806EF9B4 and 0x806ED57C: straight segments, or cubic Bezier segments
// with 0.1 tension, quarter end handles and ten arc length samples each. Routes that do not
// loop run back and forth. Indices the original would read outside the route are clamped.
class BoxRail {
public:
    enum class Signal : std::uint8_t { moved, passed, ended };

    BoxRail(const ObjectRoute&, float speed);
    // init(t, point). A point outside the route wraps around its point count: the original
    // reads past the route there, and wrapping keeps such boxes apart from their neighbours.
    void start(float t, int point);
    Signal advance();
    void setSpeed(float);
    // Interpolate the speed between the points' first settings (rail +0x17, 0x806ED3E4).
    void easeSpeeds() { easing = true; }
    Vec3 position() const { return at; }
    const ObjectPoint& point() const { return points[unsigned(cur)]; }
    float length() const { return total; }

private:
    struct Curve {
        Vec3 p0, c1, c2, p1;
        float length{}, inverse{};
        std::array<float, 10> table{};  // normalized length at each sample start
    };
    std::vector<ObjectPoint> points;
    std::vector<Curve> curves;  // smooth routes only
    bool smooth{}, bounce{};
    float base{}, speed{}, from{}, to{}, t{}, step{}, total{};
    int cur{}, next{};
    bool forward{true}, easing{};
    Vec3 at{}, span{};

    int count() const { return int(points.size()); }
    Vec3 pointAt(int) const;
    float setting(int) const;
    const Curve& curve(int) const;
    float spanLength() const;
    float stepFor(float speed) const;
    bool atEnd() const;
    void reload();
    void moveIndices();
    void stepLinear();
    void stepSmooth();
    Signal finish(Signal);
    float arcParameter(float u, const Curve&) const;
};

// One box in the common order shared by collision, the race frames and drawing: route rows in
// order, and the boxes of a launcher (212, 213) in their child order.
struct BoxSlot {
    std::size_t row;
    std::uint16_t id;
    unsigned child;
};
bool isItemBox(std::uint16_t id);
// Item box objects present in single player races (presence bit 0).
std::vector<BoxSlot> itemBoxSlots(const CourseRoute&);

// What a 118 box lands on: the push of a stationary sphere query with mask 0x6cebdfff at its
// center (Field::CourseModel::checkSphereFullPush). On a moving drivable object, carry gives
// where a point that stood at p on landing stands after the latest object update. It is empty
// on the course and on fixed objects.
struct Landing {
    Vec3 push;
    std::function<Vec3(Vec3 p)> carry;
};
using GroundProbe = std::function<std::optional<Landing>(Vec3 center, float radius)>;

// Every item box of a course and the objects that move them, advanced once per object update.
class ItemBoxes {
public:
    // objFlow is ObjFlow.bin. Its sphere for each object sets the box radius; 213 boxes use 101.
    ItemBoxes(const CourseRoute&, std::span<const std::uint8_t> objFlow);
    // 0x80829280: each 118 box tests downward in steps of 50 from its marker center with its
    // unscaled ObjFlow radius while above y = 0, then sits 180 plus the signed seventh setting
    // above the pushed contact point. A box that landed on a moving drivable object rides it
    // from then on (8082945C), keeping its place in that object's collision frame. On course slot
    // 0x24 (Thwomp Desert) such a box keeps its landing x and z and follows only the height.
    // Without a probe the boxes stay at their markers.
    void settle(const GroundProbe&, bool pinHorizontal = false);
    // One ObjectHolder update: every box, then every launcher (their boxes were pushed first).
    void update();
    std::vector<ItemBox>& boxes() { return all; }
    std::span<const ItemBox> boxes() const { return all; }

private:
    enum class Kind : std::uint8_t { fixed, ground, path, launched, line, wave };
    struct Motion {
        Kind kind{Kind::fixed};
        std::optional<BoxRail> rail;
        float dropRadius{};
        std::int16_t lift{};
        // 118 on a moving support: where it landed and how the support carries it.
        Vec3 landed{};
        std::function<Vec3(Vec3)> carry;
        // 238: delay, then the sine phase in degrees, its step and the route offset.
        int wait{};
        bool waving{};
        float amplitude{}, phase{}, phaseStep{}, offset{};
        bool restarted{};
    };
    struct Launcher {
        std::size_t first{}, count{};
        int timer{};
        std::int16_t repeat{};
        std::size_t cursor{};
        bool line{};
    };
    std::vector<ItemBox> all;
    std::vector<Motion> motions;  // parallel to all
    std::vector<Launcher> launchers;
    bool pinned{};  // carried 118 boxes keep their landing x and z

    void move(ItemBox&, Motion&);
    void launch(ItemBox&, Motion&, bool line);
};

}  // namespace native::race
