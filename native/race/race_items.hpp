#pragma once

// Offline item boxes, the item roulette, rank-based draws, held and trailing items, and what
// every item does once used, from measured item box, roulette and mushroom behavior in recorded
// races and the PAL StaticR functions cited below. The item objects, statuses and kart
// reactions live in item_effects.{hpp,cpp}.

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "course_extensions.hpp"
#include "item_boxes.hpp"
#include "item_effects.hpp"
#include "route.hpp"
#include "suspension.hpp"
#include "traffic.hpp"

namespace native::course {
class CoursePhysics;
}

namespace native::race {

struct RaceFrame;
namespace cpu {
struct Random;
}

// The weighted pick of ItemSlotData_decideItem (0x807BB42C): one draw below the weight total,
// a mushroom when every weight is zero.
Item drawItem(std::span<const std::uint16_t, itemKinds> weights, cpu::Random&);

// One ItemSlot.bin byte as a draw weight under item mode 0 (Recommended), 1 (Frantic) or 2
// (Basic), from RaceConfig+0xb80 (0x807BA9D8): trunc(scale * (byte + add)) by the item's category
// (ItemProperties +0xc). Frantic adds 3 to category 0 and scales the categories by 0.25, 1 and 4;
// Basic adds 3 to category 1 and scales them by 8, 0.25 and 0. Other modes keep the byte.
std::uint16_t itemWeight(std::uint8_t byte, Item item, unsigned mode);

struct HeldItemView {
    Item item{Item::none};  // the inventory
    unsigned count{};
    Item shown{Item::none};     // the roulette icon while it spins
    Item previous{Item::none};  // the icon it turned away from
    float reel{};               // the roulette accumulator, its turn toward the next icon
};

// A racer's roulette on one item update: whether it updated, the awarding update included, and
// the item it awarded there (ItemHolderPlayer_update 0x80797928, for the roulette sounds).
struct RouletteTick {
    bool spun{};
    Item awarded{Item::none};
};

struct ItemFrame {
    std::vector<ItemBoxView> boxes;  // in the order of itemBoxSlots
    std::array<HeldItemView, 12> racers{};
    std::vector<ItemObjectView> objects;  // held, trailing and loose item objects
    std::array<RacerStatusView, 12> status{};
    std::vector<ItemHit> hits;  // the hits of this logical tick, for scoring
    std::array<RouletteTick, 12> roulettes{};  // of the latest step
};

// The item route as item objects and the bullet follow it: ITPT points, ITPH groups and, with
// enable.rgrp, the links each lap leaves open.
struct ItemRoute {
    std::span<const RoutePoint> points;
    std::span<const RouteGroup> groups;
    const course::PathGroups* paths{};
    // The point after this one: the next in its group, or the first point of the first next
    // group that a racer on this zero-based lap may enter (0x805181F0 takes link 0). With no
    // next group it is the first group.
    unsigned next(unsigned point, std::uint8_t lap) const;
    // The point before it: the previous in its group or the last of its first previous group
    // (0x805182CC takes link 0), or the point itself when there is none.
    unsigned previous(unsigned point) const;
    // The point nearest to a position, standing in for the item point the original tracks per
    // racer (ItemPlayer +0x44), which the port does not keep.
    unsigned nearest(Vec3 position) const;
};

// Bullet Bill's controller (KartKiller): started by 0x805858AC through 0x8059B7B8, then updated
// at the start of every kart update by 0x8059BC44. It heads for one item point, moving on to the
// next when the kart comes within the point's radius or crosses the plane through it across the
// incoming leg (0x8059C29C, 0x8059CB54). Once it has run more than 480 updates, or more than 180
// with the racer at or above its target place, it starts ending and ends 71 updates later
// (0x8059CC60). A target point whose ITPT +0x12 setting is positive with units digit 1
// (0x8059D2D4) holds off both steps, as a cannon holds off the first.
class BulletRide {
public:
    static constexpr unsigned none = 255;
    // point is the racer's item point, place its place and racers the field size.
    void start(const ItemRoute&, unsigned point, unsigned place, unsigned racers);
    // One kart update from the kart's position before it moves, its zero-based lap, its place
    // and whether a cannon carries it. False on the update the ride ends: that update drives
    // without it.
    bool update(const ItemRoute&, Vec3 position, std::uint8_t lap, unsigned place, bool cannon);
    unsigned target() const { return point; }
    unsigned count() const { return counter; }
    unsigned targetPlace() const { return goal; }
    bool ending() const { return closing; }

private:
    unsigned point{none}, before{none};  // +0x10 the target point, +0x11 the one it came from
    unsigned counter{};                  // +0x12
    unsigned goal{1};                    // +0x14 the place that allows an early end
    bool closing{};                      // +0x30
    bool held{};                         // +0x44 bit 3 from the target point
    void aim(const ItemRoute&, unsigned target);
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
    // Items racers start holding, for isolated checks of single items. Races leave it empty. A
    // thunder cloud forms over the racer at once, as on an award.
    std::array<Item, 12> held{none12()};
    // Retro Rewind's Thundercloud Type (setting 0x6a003, read by its hook at 0x803D1888): 0, the
    // default, makes a strike's holder Mega instead of shrinking it, and 1 strikes as on PAL.
    unsigned cloudType{};
    // Each racer's team in a team race or battle. PAL never passes a cloud to a teammate
    // (0x807B0B4C); Retro Rewind does.
    std::optional<std::array<std::uint8_t, 12>> teams{};
    // The tables boxes draw from (ItemSlotData setup, 0x807BAF48 and 0x807BBB00): 0 for humans
    // and 1 for CPUs in races, 6 and 7 in an offline Balloon Battle, 8 and 9 in Coin Runners.
    unsigned humanTable{0}, cpuTable{1};
    // The item mode every table but the special box rows (table 5) is weighted by (itemWeight).
    unsigned itemMode{};
    // A battle red shell homes on the nearest active opponent ahead instead of the racer one place
    // in front (inferred, the original target search is not ported). A battle kart's running
    // action is never replaced (ActionGate::battle).
    bool battle{};

private:
    static constexpr std::array<Item, 12> none12() {
        std::array<Item, 12> items{};
        items.fill(Item::none);
        return items;
    }
};

// What this tick's kart update tells the items: the bumps it resolved, in that order, the
// racers no thunder cloud may stay with past its first 30 updates or move to (in a cannon,
// lowered back onto the course or landing there, or out of a battle), and the traffic its kart
// object checks met. Star, Mega and Bullet karts are known to the items already.
struct KartTick {
    std::span<const KartContact> contacts{};
    unsigned cloudless{};
    std::span<const TrafficHit> traffic{};
};

// Item boxes, held items and their effects for up to twelve racers. Racer 0 is the player and
// table 0 draws for it. Each racer has its own inventory, roulette, trailing items and item
// control. CPU controls come from cpu::ItemControl through the scene.
class RaceItems {
public:
    static constexpr unsigned mushroomFrames = 90;
    // itemSlot is ItemSlot.bin from Race/Common.szs, or ItemSlotRR.bin from the Retro Rewind
    // common assets. Draws use the human and CPU tables of ItemRules by place (0 and 1 in a Grand
    // Prix) and table 5 for the special box rows. Every table but 5 is weighted by the rules' item
    // mode. Every roulette shows icons from the weighted human table or table 5.
    // kartParam (Common kartParam.bin) gives each vehicle's mega and shrink scales; without it
    // both stay 1. driverBrres (Common driver.brres) holds the crush recovery press_scale_up.
    RaceItems(const CourseRoute&, std::span<const std::uint8_t> itemSlot, std::span<const std::uint8_t> objFlow,
              bool retro, ItemRules rules = {}, std::span<const std::uint8_t> kartParam = {},
              std::span<const std::uint8_t> driverBrres = {});
    // Drops the 118 boxes onto the course before the first update (ItemBoxes::settle).
    void settleBoxes(const GroundProbe& probe, bool pinHorizontal = false) { crates.settle(probe, pinHorizontal); }

    // Item objects collide with this course and fall off it. Without one they keep their height
    // and ignore walls. The course must outlive the items.
    void useCourse(const course::CoursePhysics& course) { physics = &course; }
    // The course's enable.rgrp masks, which close item route links by lap. Without them every
    // link stays open.
    void usePaths(course::PathGroups groups) { paths = std::move(groups); }

    // Once per simulated update, after the karts have moved. The boxes first take their object
    // update, from the first flyover update on. previous is the frame before this tick: its
    // poses are the start-of-tick poses the boxes and item objects test against and its places
    // rank the draws and aim the homing shells. controls holds each racer's item control this
    // tick. Before GO only the box objects and the control edges are tracked. Only active racers
    // take boxes, are hit or use items: the scene leaves out empty grid slots, finishers, karts
    // in a cannon and falling karts. Their edges and roulettes still run. Draws use the race's
    // shared random stream, and the item effects take no numbers from it. As in the item
    // manager, karts touch objects first, then a fresh press uses, equips or releases, the
    // roulette updates and the objects move. Returns the racers that used a mushroom this tick
    // as a bit mask; their boost, like every drive() effect, applies from the next tick. A racer
    // takes only the boxes that presence, this update's enable.cobj state, lets it collide with
    // (803CA8AC). The kart bumps pass thunder clouds on before anything else, as the kart update
    // runs ahead of the items. Traffic hits that start an action take it as courseHit() does,
    // with the hit's knock and the racer's vehicle in previous, once each racer's press has aged
    // and before the item objects touch.
    unsigned step(const RaceFrame& previous, unsigned active, std::span<const ItemControl, 12> controls,
                  cpu::Random& random, bool racing, const course::ObjectPresence& presence = {},
                  KartTick karts = {});
    // The same with button presses only, the stick held neutral.
    unsigned step(const RaceFrame& previous, unsigned active, unsigned buttons, cpu::Random& random, bool racing,
                  const course::ObjectPresence& presence = {}, KartTick karts = {});

    ItemFrame view() const;
    std::span<const ItemBox> boxes() const { return crates.boxes(); }
    const HeldItemView& held(unsigned racer) const { return holders.at(racer).inventory; }
    const Roulette& roulette(unsigned racer) const { return holders.at(racer).roulette; }
    // A table's draw weights by place (special rows for table 5), empty when the file lacks it.
    using Weights = std::array<std::uint16_t, itemKinds>;
    std::span<const Weights> weights(unsigned table) const { return tables.at(table); }
    // The objects out on the kart that the racer can still release (ItemHolder +0xC8, +0x104):
    // their kind as a single item (a red triple reads redShell) and how many there are.
    struct Equipped {
        Item item{Item::none};
        unsigned count{};
    };
    Equipped equipped(unsigned racer) const;
    // The effects a racer drives with on its next update.
    const ItemDrive& drive(unsigned racer) const { return drives.at(racer); }
    // The status as the latest kart update and item step left it, which the view draws.
    const KartStatus& status(unsigned racer) const { return statuses.at(racer); }
    // The status and size after the kart updates that follow the latest step, for checks that
    // run between those updates and the next step, such as the traffic's.
    KartStatus moved(unsigned racer) const;
    float movedSize(unsigned racer) const;
    // Every hit so far, in the order they happened.
    std::span<const ItemHit> hits() const { return log; }
    // Damage from a course object, such as traffic: the same KartAction, crush press and holder
    // loss as an item hit, without an entry in hits(). Star and bullet karts take nothing. False
    // when nothing started. Call between steps; the reaction drives from the next step's drive().
    // knock and bike are KartAction::start's.
    bool courseHit(unsigned racer, int actionId, float side = 1, Vec3 knock = {}, bool bike = false);
    // A kart fell off the course and is being moved back (PlayerSub10_doRespawn, 0x80798848):
    // its inventory, roulette, trailing items, action and press are cleared.
    void respawn(unsigned racer);
    // The kart's size: its mega scale, or between 1 and its shrunk scale as the shrink factor moves.
    float kartSize(unsigned racer) const;
    // The battle stage has ended (RaceManager stage 4): from now on no kart starts an action.
    // Running ones still finish. Call before the update's step. Races ignore it.
    void endBattleStage() {
        if (battle) gate = ActionGate::closed;
    }

    // The live item objects, for tests and the renderer.
    struct Thing {
        // spent: broken or used up during this update. It takes no further part and is erased
        // once the pass over the objects ends, before step(), courseHit() or respawn() return.
        // blast: a bomb or blue shell that went off. Its age restarts at 0 on the object update
        // that enters it and it lives through age 85.
        enum class State : std::uint8_t { trailing, orbiting, moving, resting, blast, spent };
        std::uint32_t id{};
        ItemObject kind{};
        State state{};
        unsigned owner{}, age{}, slot{};
        Vec3 position{}, velocity{}, heading{0, 0, 1};
        float speed{}, spin{};
        int target{-1};     // racer a homing shell follows
        unsigned point{};   // next item route point
        unsigned grace{};   // updates the owner cannot touch it
        bool grounded{};
        bool entered{};       // a blast's object update ran; until then it touches as the object it was
        float blastScale{};   // an entered blast's scale, which multiplies its contact radius
    };
    std::span<const Thing> things() const { return objects; }

    // A thunder cloud (ItemObjThunder: spawn 0x807AF234, update 0x807AF76C, bump 0x807B0B4C,
    // pass 0x807B1108). It strikes its holder when elapsed reaches cloudFrames. age counts the
    // updates since the award and, unlike elapsed, no pass changes it.
    struct Cloud {
        std::uint32_t id{};
        unsigned holder{};
        int passer{-1};  // the racer who passed it on last
        unsigned elapsed{}, age{}, passes{};
        int wait{};      // updates before it can pass again
        unsigned born{};  // the item clock of its award; it first updates on the next
        Vec3 position{};
    };
    std::span<const Cloud> clouds() const { return thunder; }

private:
    struct Holder {
        HeldItemView inventory;
        Roulette roulette;
        std::vector<Item> pool;  // icons the spinning roulette shows
        unsigned goldenTimer{};
        bool button{}, forward{}, backward{};
        // Equipped objects (ItemHolderPlayer+0xb4): their ids and the item they came from.
        std::vector<std::uint32_t> trail;
        Item trailItem{Item::none};
        bool releaseOnLift{};  // a single trailing object leaves when the button is let go
        bool equipped{};       // the inventory item is out on the kart
        unsigned dropTimer{};  // set to 10 by a hit while holding, drops at 7, 5 and 3
        BulletRide bullet;
    };
    struct Kart {
        float megaScale{1}, shrinkScale{1};
        unsigned vehicle{};
    };
    std::array<std::vector<Weights>, 10> tables{};
    unsigned humanTable{}, cpuTable{1};
    bool battle{};
    ActionGate gate{};
    ItemBoxes crates;
    std::array<Holder, 12> holders{};
    std::array<int, 4> timers{};  // lightning, blue shell, blooper, POW
    bool retro{}, boxesOn{true}, started{};
    bool megaCloud{};
    std::optional<std::array<std::uint8_t, 12>> teams;
    std::vector<Cloud> thunder;
    // Effects
    const course::CoursePhysics* physics{};
    std::vector<RoutePoint> itemPoints;
    std::vector<RouteGroup> itemGroups;
    std::optional<course::PathGroups> paths;
    std::span<const std::uint8_t> kartTable;
    std::vector<float> recovery;  // press_scale_up Y by frame
    std::vector<Thing> objects;
    std::uint32_t nextId{1};
    std::array<KartStatus, 12> statuses{};
    std::array<ItemDrive, 12> drives{};
    std::array<Kart, 12> karts{};
    std::vector<ItemHit> log;
    std::size_t tickHits{};  // the first entry of log from the latest tick
    std::array<RouletteTick, 12> spins{};  // the roulettes of the latest step
    unsigned clock{};
    unsigned racerCount{12};
    unsigned activeRacers{};  // the active mask of the latest step

    void collect(unsigned racer, const ItemBox&, unsigned place, cpu::Random&);
    Item draw(const Weights& weights, cpu::Random&, unsigned racer) const;
    unsigned use(unsigned racer, const RaceFrame& previous, unsigned active);
    // item_effects.cpp
    void equip(unsigned racer, Item item, const RaceFrame& previous);
    void release(unsigned racer, const RaceFrame& previous);
    void instant(unsigned racer, Item item, const RaceFrame& previous, unsigned active);
    void touch(const RaceFrame& previous, unsigned active);
    void move(const RaceFrame& previous, unsigned active);
    void carry(const RaceFrame& previous);
    void ageStatus();
    void updateStatus(const RaceFrame& previous, unsigned active, unsigned cloudless);
    void updatePresses();
    float sizeOf(unsigned racer, const KartStatus& status) const;
    void rams(const RaceFrame& previous, unsigned active);
    bool damage(unsigned victim, int actionId, ItemObject kind, unsigned owner, float side = 1, Vec3 knock = {});
    void detonate(Thing& thing);
    void burst(Thing& thing);
    void blasted(unsigned victim, int actionId, const Thing& thing);
    bool react(unsigned victim, int actionId, float side, Vec3 knock, bool bike = false);
    void hitHolder(unsigned racer);
    void detach(const Thing& thing);
    void settle(unsigned racer);
    void spawnCloud(unsigned racer);
    bool hasCloud(unsigned racer) const;
    bool cloudBlocked(unsigned racer, unsigned cloudless) const;
    void passClouds(std::span<const KartContact> contacts, unsigned cloudless);
    void updateClouds(unsigned cloudless);
    void strike(const Cloud& cloud);
    void sweep();
    void spawn(Thing thing);
    ItemRoute itemRoute() const { return {itemPoints, itemGroups, paths ? &*paths : nullptr}; }
    void kartScales(unsigned racer, unsigned vehicle);
};

}  // namespace native::race
