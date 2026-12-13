#pragma once

// Offline item boxes, the item roulette, rank-based draws, held items and the mushroom boost,
// from measured item box, roulette and mushroom behavior in recorded races and the PAL
// StaticR functions cited below. Every item can be drawn and held. Only the mushroom
// kinds have an effect when used. See RaceItems::step.

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "route.hpp"
#include "suspension.hpp"

namespace native::race {

struct RaceFrame;
namespace cpu {
struct Random;
}

enum class Item : std::uint8_t {
    greenShell, redShell, banana, fakeBox, mushroom, tripleMushroom, bomb, blueShell, lightning, star,
    goldenMushroom, megaMushroom, blooper, pow, thunderCloud, bulletBill, tripleGreen, tripleRed, tripleBanana,
    none = 20,
};
inline constexpr unsigned itemKinds = 19;
// Uses per box for each item.
unsigned itemCount(Item);
// The weighted pick of ItemSlotData_decideItem (0x807BB42C): one draw below the weight total,
// a mushroom when every weight is zero.
Item drawItem(std::span<const std::uint16_t, itemKinds> weights, cpu::Random&);

struct ItemBoxView {
    bool visible{true};
    float scale{.9f}, lift{};  // uniform model scale and vertical offset
};

struct HeldItemView {
    Item item{Item::none};  // the inventory
    unsigned count{};
    Item shown{Item::none};     // the roulette icon while it spins
    Item previous{Item::none};  // the icon it turned away from
    float reel{};               // the roulette accumulator, its turn toward the next icon
};

struct ItemFrame {
    std::vector<ItemBoxView> boxes;  // RaceItems::itemBox objects in route order
    std::array<HeldItemView, 12> racers{};
};

// ObjItemBox (0x808285B0, 0x80828860). After a hit the box is hidden for its delay, returns
// on the update that finds the old counter equal to the delay, is drawn from the next one and
// collides again from its tenth.
struct ItemBox {
    static constexpr unsigned settled = 19;  // the return animation covers counters 1 to 18
    Vec3 center;          // marker raised by 180 plus the signed seventh setting
    float radius{193.5f};  // ObjFlow sphere radius at the settled scale 0.9
    unsigned delay{150};
    bool fast{};                         // settings[5] 2 to 4: a 45 frame roulette without early stops
    std::uint16_t humanRow{}, cpuRow{};  // 0 or 255 by place, 1 to 16 special rows
    bool active{true};
    unsigned counter{settled};

    static ItemBox place(const CourseObject&, float flowRadius);
    void update();
    bool collidable() const { return active && counter >= 10; }
    void hit() { active = false, counter = 0; }
    ItemBoxView view() const;
};

// Kart object hull (0x8081D090) against a box sphere (0x80834348): the closest distance from
// the center to the convex hull of the posed points, against the sum of both radii. The hull
// points and the 70 unit margin scale with the kart. The pose is row-major 3x4.
float hullGap(const course::Transform3& pose, unsigned vehicle, float kartScale, Vec3 center, float radius);
// Exact distance from a point to the convex hull of up to seven points.
double hullDistance(std::span<const Vec3> points, Vec3 point);
std::span<const Vec3> hullPoints(unsigned vehicle);

// ItemRoulette (0x807B9FB0 start, 0x807BA37C update). The spin phase cycles icons each time
// the accumulator passes 1. A fresh item press from the 60th update stops a normal roulette
// early. Once stopping, the next crossing shows the decided item and the one after awards it,
// unless the decided item already showed.
struct Roulette {
    bool spinning{}, stopping{}, fast{};
    unsigned frame{}, duration{};
    float speed{}, accumulator{};
    Item shown{Item::none}, previous{Item::none}, decided{Item::none};

    void start(Item item, Item firstShown, bool fastBox);
    // Returns true on the update that awards the decided item.
    template <class Next>
    bool update(bool freshPress, Next next) {
        ++frame;
        speed = speed * .9675f + .002f;
        accumulator += speed;
        if (!stopping) {
            if (accumulator >= 1) {
                accumulator -= 1;
                previous = shown;
                shown = next(shown);
            }
            stopping = frame > duration || (freshPress && frame >= 60 && !fast);
        } else if (accumulator >= 1) {
            if (shown == decided) {
                *this = {};
                return true;
            }
            accumulator -= 1;
            previous = shown;
            shown = decided;
        }
        return false;
    }
};

// Race setup. A Grand Prix uses the defaults. A time trial turns the boxes off and starts each
// human and each recorded ghost, all with their own racer index, with three mushrooms.
struct ItemRules {
    bool boxes{true};
    unsigned tripleMushrooms{};  // racers that start holding three mushrooms, as a bit mask
};

// Item boxes and held items for up to twelve racers. Racer 0 is the player and table 0 draws
// for it. Each racer has its own inventory, roulette and item control. CPUs hold what they
// draw but never press.
class RaceItems {
public:
    static constexpr unsigned mushroomFrames = 90;
    // The logical boxes: stationary item boxes (ObjFlow 101) present in single player races.
    static bool itemBox(const CourseObject&);

    // itemSlot is ItemSlot.bin from Race/Common.szs, or ItemSlotRR.bin from the Retro Rewind
    // common assets. Grand Prix draws use table 0 for the player and 1 for CPUs by place, and
    // table 5 for the special box rows.
    RaceItems(const CourseRoute&, std::span<const std::uint8_t> itemSlot, std::span<const std::uint8_t> objFlow,
              bool retro, ItemRules rules = {});

    // Once per logical tick, after the karts have moved. previous is the frame before this tick:
    // its poses are the start-of-tick poses the boxes test against and its places rank the draws.
    // buttons holds each racer's item control this tick as a bit mask. Before GO only its edges
    // are tracked. Only active racers take boxes and use items: the scene leaves out empty grid
    // slots, finishers, karts in a cannon and falling karts. Their edges and roulettes still run.
    // Draws use the race's shared random stream. As in the item manager, a fresh press first
    // uses a held item and only then does the roulette update, so an award is usable from the
    // next tick. Returns the racers that used a mushroom this tick as a bit mask; their boost
    // applies from the next tick.
    unsigned step(const RaceFrame& previous, unsigned active, unsigned buttons, cpu::Random& random, bool racing);

    ItemFrame view() const;
    std::span<const ItemBox> boxes() const { return crates; }
    const HeldItemView& held(unsigned racer) const { return holders.at(racer).inventory; }
    const Roulette& roulette(unsigned racer) const { return holders.at(racer).roulette; }

private:
    using Row = std::array<std::uint8_t, itemKinds>;
    struct Holder {
        HeldItemView inventory;
        Roulette roulette;
        std::vector<Item> pool;  // icons the spinning roulette shows
        unsigned goldenTimer{};
        bool button{};
    };
    std::array<std::vector<Row>, 6> tables{};
    std::vector<ItemBox> crates;
    std::array<Holder, 12> holders{};
    std::array<int, 4> timers{};  // lightning, blue shell, blooper, POW
    bool retro{}, boxesOn{true}, started{};

    void collect(unsigned racer, const ItemBox&, unsigned place, cpu::Random&);
    Item draw(const Row& weights, cpu::Random&) const;
    unsigned use(unsigned racer);
};

}  // namespace native::race
