#include "race_items.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

#include "race_frame.hpp"
#include "rank_manager.hpp"

namespace native::race {
namespace {

using enum Item;
using Weights = RaceItems::Weights;

constexpr unsigned index(Item item) { return static_cast<unsigned>(item); }
constexpr unsigned index(ItemObject kind) { return static_cast<unsigned>(kind); }
constexpr bool isShellKind(ItemObject kind) {
    return kind == ItemObject::greenShell || kind == ItemObject::redShell || kind == ItemObject::blueShell;
}

// ItemObj kinds (0x809C36A0) share draw limits: live, held and pending objects of a kind must
// stay below its limit.
unsigned objectKind(unsigned item) { return static_cast<unsigned>(objectOf(Item(item))); }
constexpr std::array<std::uint8_t, 15> drawLimit{12, 8, 16, 12, 3, 1, 1, 6, 2, 3, 1, 1, 2, 1, 1};
// ItemSlotData+0x34 to +0x40: set at GO, then counting down. Lightning, blooper and POW restart on use.
constexpr std::array<int, 4> lockout{1800, 1800, 900, 1200};
constexpr int lockedBy(unsigned kind) { return kind == 6 ? 0 : kind == 5 ? 1 : kind == 10 ? 2 : kind == 11 ? 3 : -1; }
constexpr unsigned goldenFrames = 450;
// The item mode category of each item (ItemProperties +0xc).
constexpr std::array<std::uint8_t, itemKinds> category{0, 1, 0, 1, 0, 1, 1, 2, 2, 2, 2, 2, 1, 1, 1, 2, 1, 2, 2};

// Object hulls by vehicle (0x8081D090): 36 vehicles and the fallback, with a 70 unit margin.
struct Hull {
    unsigned count;
    std::array<Vec3, 7> points;
};
constexpr float hullMargin = 70;
constexpr std::array<Hull, 37> hulls{{
    {2, {{{0, 35, -40}, {0, 35, 25}}}},
    {4, {{{0, 60, 10}, {10, 35, -50}, {-10, 35, -50}, {0, 35, 65}}}},
    {4, {{{0, 135, 30}, {25, 35, -95}, {-25, 35, -95}, {0, 35, 105}}}},
    {4, {{{0, 120, 0}, {0, 95, -55}, {0, 10, -15}, {0, 10, 20}}}},
    {5, {{{0, 55, -25}, {20, -5, -85}, {-20, -5, -85}, {20, -5, 60}, {-20, -5, 60}}}},
    {5, {{{0, 85, 30}, {60, 5, -95}, {-60, 5, -95}, {50, 5, 130}, {-50, 5, 130}}}},
    {3, {{{0, 25, -10}, {0, 5, -60}, {0, 5, 40}}}},
    {4, {{{0, 60, -10}, {15, 25, -80}, {-15, 25, -80}, {0, 25, 80}}}},
    {5, {{{0, 80, 0}, {30, 0, -105}, {-30, 0, -105}, {25, 0, 105}, {-25, 0, 105}}}},
    {3, {{{0, 40, 0}, {0, 25, -10}, {0, 25, 10}}}},
    {4, {{{0, 50, 0}, {0, 25, 50}, {-25, 25, -20}, {25, 25, -20}}}},
    {5, {{{0, 95, -10}, {35, -25, -115}, {-35, -25, -115}, {35, -25, 85}, {-35, -25, 85}}}},
    {5, {{{0, 55, -10}, {25, -10, -40}, {-25, -10, -40}, {-25, -10, 30}, {25, -10, 30}}}},
    {5, {{{0, 60, 0}, {12, 5, -55}, {-12, 5, -55}, {8, 5, 35}, {-8, 5, 35}}}},
    {5, {{{0, 120, 30}, {25, 30, -75}, {-25, 30, -75}, {20, 30, 115}, {-20, 30, 115}}}},
    {3, {{{20, 20, -30}, {-20, 20, -30}, {0, 20, 80}}}},
    {5, {{{0, 60, 0}, {25, 20, -60}, {-25, 20, -60}, {20, 20, 75}, {-20, 20, 75}}}},
    {7, {{{0, 100, 50}, {60, 20, -110}, {-60, 20, -110}, {60, -40, -110}, {-60, -40, -110}, {50, 0, 130}, {-50, 0, 130}}}},
    {3, {{{0, 40, 0}, {0, 5, -15}, {0, 5, 20}}}},
    {3, {{{0, 75, 10}, {0, 10, -20}, {0, 10, 20}}}},
    {3, {{{0, 110, -15}, {0, -5, -35}, {0, -5, 40}}}},
    {3, {{{0, 25, 10}, {0, -10, -45}, {0, -10, 50}}}},
    {3, {{{0, 50, 15}, {0, 5, -30}, {0, 5, 35}}}},
    {3, {{{0, 105, -10}, {0, -5, -50}, {0, -5, 45}}}},
    {3, {{{0, 40, -10}, {0, 15, -15}, {0, 15, 5}}}},
    {3, {{{0, 70, 10}, {0, 10, -40}, {0, 10, 15}}}},
    {4, {{{0, 110, 35}, {0, 70, -65}, {0, -10, -75}, {0, -5, 85}}}},
    {3, {{{0, 40, 0}, {0, 10, 20}, {0, 10, -5}}}},
    {3, {{{0, 75, 10}, {0, 10, -25}, {0, 10, 20}}}},
    {3, {{{0, 120, 35}, {0, -15, -45}, {0, -15, 100}}}},
    {3, {{{0, 35, -20}, {0, 0, -70}, {0, 0, 20}}}},
    {3, {{{0, 50, 20}, {0, 15, -50}, {0, 15, 30}}}},
    {3, {{{0, 105, -20}, {0, -15, -60}, {0, -15, 75}}}},
    {3, {{{0, 35, 10}, {0, -5, -45}, {0, -5, 50}}}},
    {3, {{{0, 50, 20}, {0, -5, -35}, {0, -5, 42}}}},
    {4, {{{0, 120, 35}, {20, -5, -85}, {-20, -5, -85}, {0, -5, 100}}}},
    {7, {{{0, 140, 10}, {-60, 70, 40}, {60, 70, 40}, {0, -40, -160}, {-60, -40, 50}, {60, -40, 50}, {0, -40, 160}}}},
}};

}  // namespace

Item drawItem(std::span<const std::uint16_t, itemKinds> weights, cpu::Random& random) {
    std::uint16_t total = 0;
    for (const auto weight : weights) total = std::uint16_t(total + weight);
    auto roll = std::uint16_t(random.below(total));
    for (unsigned item = 0; item < itemKinds; ++item) {
        if (roll < weights[item]) return Item(item);
        roll = std::uint16_t(roll - weights[item]);
    }
    return mushroom;
}

std::uint16_t itemWeight(std::uint8_t byte, Item item, unsigned mode) {
    // By mode and category, from 0x808A62EC to 0x808A6328.
    constexpr std::array<std::array<float, 3>, 3> scale{{{1, 1, 1}, {.25f, 1, 4}, {8, .25f, 0}}};
    constexpr std::array<std::array<unsigned, 3>, 3> add{{{0, 0, 0}, {3, 0, 0}, {0, 3, 0}}};
    if (mode > 2 || index(item) >= itemKinds) return byte;
    const unsigned c = category[index(item)];
    return std::uint16_t(unsigned(scale[mode][c] * float(byte + add[mode][c])));
}

std::span<const Vec3> hullPoints(unsigned vehicle) {
    const auto& hull = hulls[std::min<unsigned>(vehicle, hulls.size() - 1)];
    return std::span(hull.points).first(hull.count);
}

double hullDistance(std::span<const Vec3> points, Vec3 point) {
    // The closest point lies on a simplex of at most four of the points. Project onto each.
    double best = std::numeric_limits<double>::infinity();
    const unsigned n = unsigned(points.size());
    for (unsigned mask = 1; mask < 1u << n; ++mask) {
        if (std::popcount(mask) > 4) continue;
        std::array<unsigned, 4> pick{};
        unsigned k = 0;
        for (unsigned i = 0; i < n; ++i)
            if (mask >> i & 1) pick[k++] = i;
        const Vec3 o = points[pick[0]];
        const unsigned m = k - 1;
        std::array<std::array<double, 3>, 3> e{};
        for (unsigned a = 0; a < m; ++a) {
            const Vec3 d = points[pick[a + 1]] - o;
            e[a] = {d.x, d.y, d.z};
        }
        const std::array<double, 3> q{double(point.x) - o.x, double(point.y) - o.y, double(point.z) - o.z};
        auto dotd = [](const std::array<double, 3>& a, const std::array<double, 3>& b) {
            return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
        };
        // Gram system for the edge weights, solved by elimination with partial pivoting.
        std::array<std::array<double, 4>, 3> g{};
        for (unsigned a = 0; a < m; ++a) {
            for (unsigned b = 0; b < m; ++b) g[a][b] = dotd(e[a], e[b]);
            g[a][m] = dotd(q, e[a]);
        }
        bool singular = false;
        for (unsigned c = 0; c < m && !singular; ++c) {
            unsigned pivot = c;
            for (unsigned r = c + 1; r < m; ++r)
                if (std::abs(g[r][c]) > std::abs(g[pivot][c])) pivot = r;
            if (std::abs(g[pivot][c]) < 1e-9) {
                singular = true;
                break;
            }
            std::swap(g[c], g[pivot]);
            for (unsigned r = 0; r < m; ++r) {
                if (r == c) continue;
                const double f = g[r][c] / g[c][c];
                for (unsigned j = c; j <= m; ++j) g[r][j] -= f * g[c][j];
            }
        }
        if (singular) continue;
        std::array<double, 3> closest{0, 0, 0};
        double sum = 0;
        bool inside = true;
        for (unsigned a = 0; a < m; ++a) {
            const double weight = g[a][m] / g[a][a];
            inside = inside && weight >= 0;
            sum += weight;
            for (unsigned c = 0; c < 3; ++c) closest[c] += weight * e[a][c];
        }
        if (!inside || sum > 1) continue;
        best = std::min(best, std::hypot(q[0] - closest[0], q[1] - closest[1], q[2] - closest[2]));
    }
    return best;
}

float hullGap(const course::Transform3& m, unsigned vehicle, float kartScale, Vec3 center, float radius) {
    std::array<Vec3, 7> world{};
    const auto local = hullPoints(vehicle);
    for (unsigned i = 0; i < local.size(); ++i) {
        const Vec3 p = local[i] * kartScale;
        world[i] = {m[0] * p.x + m[1] * p.y + m[2] * p.z + m[3], m[4] * p.x + m[5] * p.y + m[6] * p.z + m[7],
                    m[8] * p.x + m[9] * p.y + m[10] * p.z + m[11]};
    }
    const double distance = hullDistance(std::span(world).first(local.size()), center);
    return float(distance - (double(hullMargin * kartScale) + radius));
}

void Roulette::start(Item item, Item firstShown, bool fastBox) {
    *this = {};
    spinning = true;
    fast = fastBox;
    duration = fast ? 45 : 184;
    speed = fast ? .17f : 1.1f;
    shown = firstShown;
    decided = item;
}

RaceItems::RaceItems(const CourseRoute& route, std::span<const std::uint8_t> itemSlot,
                     std::span<const std::uint8_t> objFlow, bool retroMode, ItemRules rules,
                     std::span<const std::uint8_t> kartParam, std::span<const std::uint8_t> driverBrres)
    : humanTable(rules.humanTable), cpuTable(rules.cpuTable), battle(rules.battle),
      gate(rules.battle ? ActionGate::battle : ActionGate::race), crates(route, objFlow),
      retro(retroMode), boxesOn(rules.boxes), megaCloud(retroMode && rules.cloudType == 0), teams(rules.teams),
      itemPoints(route.itemPoints), itemGroups(route.itemGroups), kartTable(kartParam),
      recovery(pressRecovery(driverBrres)) {
    // Byte 0 counts the tables. Each has places and items, then its weights item by item.
    std::size_t at = 1;
    // The six race tables are required. The battle tables follow them in the game's files.
    if (itemSlot.empty() || itemSlot[0] < 6) throw std::runtime_error("Invalid ItemSlot.bin");
    for (unsigned t = 0; t < std::min<unsigned>(itemSlot[0], unsigned(tables.size())); ++t) {
        auto& table = tables[t];
        if (itemSlot.size() < at + 2) throw std::runtime_error("Truncated ItemSlot.bin");
        const unsigned places = itemSlot[at], items = itemSlot[at + 1];
        at += 2;
        // Race tables rank twelve places; the battle tables have three rows.
        if (items != itemKinds || places < (t < 6 ? 12u : 3u) || itemSlot.size() < at + places * items)
            throw std::runtime_error("Invalid ItemSlot.bin table");
        table.resize(places);
        // The special box rows keep their bytes (0x807BAF48 loads them unweighted).
        for (unsigned item = 0; item < items; ++item)
            for (auto& row : table) row[item] = t == 5 ? itemSlot[at++] : itemWeight(itemSlot[at++], Item(item), rules.itemMode);
    }
    for (const unsigned t : {humanTable, cpuTable})
        if (t >= tables.size() || t == 5 || tables[t].empty()) throw std::out_of_range("Invalid item table");
    for (unsigned racer = 0; racer < holders.size(); ++racer)
        if (rules.tripleMushrooms >> racer & 1) holders[racer].inventory = {tripleMushroom, 3, none};
    for (unsigned racer = 0; racer < holders.size(); ++racer) {
        const Item item = rules.held[racer];
        if (item == thunderCloud)
            spawnCloud(racer);
        else if (item != none)
            holders[racer].inventory = {item, itemCount(item), none};
    }
}

Item RaceItems::draw(const Weights& weights, cpu::Random& random, unsigned racer) const {
    // ItemSlotData_decideItem (0x807BB42C): live, held, trailing and still spinning objects count
    // against each kind's limit.
    std::array<unsigned, drawLimit.size()> counted{};
    bool bullets = false, triples = objects.size() > 30;
    for (unsigned i = 0; i < holders.size(); ++i) {
        const auto& holder = holders[i];
        if (holder.inventory.item != none && holder.trail.empty())
            counted[objectKind(index(holder.inventory.item))] += holder.inventory.count;
        if (holder.roulette.spinning)
            counted[objectKind(index(holder.roulette.decided))] += itemCount(holder.roulette.decided);
        if (holder.trail.size() > 1 || holdMode(holder.trailItem) >= 2) triples |= i == racer;
        bullets |= statuses[i].bullet;
    }
    for (const auto& thing : objects) ++counted[index(thing.kind)];
    counted[index(ItemObject::cloud)] += unsigned(thunder.size());
    const auto& self = statuses[racer];
    std::array<std::uint16_t, itemKinds> allowed{};
    for (unsigned item = 0; item < (triples ? 16u : itemKinds); ++item) {
        const unsigned kind = objectKind(item);
        const int timer = lockedBy(kind);
        if (timer >= 0 && timers[timer] > 0) continue;
        if (counted[kind] >= drawLimit[kind]) continue;
        if ((Item(item) == megaMushroom || Item(item) == thunderCloud) && self.mega) continue;
        if (Item(item) == thunderCloud && self.star) continue;
        if (Item(item) == bulletBill && bullets) continue;
        allowed[item] = weights[item];
    }
    return drawItem(allowed, random);
}

void RaceItems::collect(unsigned racer, const ItemBox& box, unsigned place, cpu::Random& random) {
    auto& holder = holders[racer];
    const unsigned setting = racer == 0 ? box.humanRow : box.cpuRow;
    const bool special = setting >= 1 && setting <= tables[5].size();
    const auto& table = tables[special ? 5 : racer == 0 ? humanTable : cpuTable];
    const Weights& weights = table[special ? setting - 1 : std::clamp(place, 1u, unsigned(table.size())) - 1];
    const Item decided = draw(weights, random, racer);
    // The roulette shows the human table for CPUs too (0x807BB8D0), 0 in a Grand Prix, 2 in VS
    // and 6 or 8 in a battle, with the items its item mode leaves a weight (0x807BA9D8 builds the
    // pools after weighting): the drawn special row, the row at the pickup place (a battle's item row) in Retro
    // Rewind and for per-place boxes, otherwise every item of the table (0x807BAD20).
    const auto& shown = special ? table : tables[humanTable];
    const Weights& shownRow = special ? weights : shown[std::clamp(place, 1u, unsigned(shown.size())) - 1];
    holder.pool.clear();
    const bool byRow = special || retro || setting == 255;
    for (unsigned item = 0; item < itemKinds; ++item)
        if (byRow ? shownRow[item] != 0 : std::ranges::any_of(shown, [&](const Weights& row) { return row[item] != 0; }))
            holder.pool.push_back(Item(item));
    if (holder.pool.empty()) holder.pool.push_back(mushroom);
    auto first = holder.pool[random.below(unsigned(holder.pool.size()))];
    holder.roulette.start(decided, first, box.fast);
}

unsigned RaceItems::use(unsigned racer, const RaceFrame& previous, unsigned active) {
    auto& holder = holders[racer];
    auto& inventory = holder.inventory;
    const Item item = inventory.item;
    const int timer = lockedBy(objectKind(index(item)));
    if (timer == 0 || timer >= 2) timers[timer] = lockout[timer];
    if (item == goldenMushroom) {
        // Boosts on each press until its window closes in the inventory tick.
        if (!holder.goldenTimer) holder.goldenTimer = goldenFrames;
        statuses[racer].ink = 0;
        return 1u << racer;
    }
    if (holdMode(item)) {
        // Held items attach to the kart and stay in the inventory until the last one leaves.
        equip(racer, item, previous);
        holder.equipped = true;
        return 0;
    }
    instant(racer, item, previous, active);
    if (--inventory.count == 0) inventory = {};
    if (item != mushroom && item != tripleMushroom) return 0;
    statuses[racer].ink = 0;  // PlayerSub10_activateMushroom clears the ink (0x8057F3D8)
    return 1u << racer;
}

unsigned RaceItems::step(const RaceFrame& previous, unsigned active, unsigned buttons, cpu::Random& random,
                         bool racing, const course::ObjectPresence& presence, KartTick karts) {
    std::array<ItemControl, 12> controls{};
    for (unsigned racer = 0; racer < controls.size(); ++racer) controls[racer].button = buttons >> racer & 1;
    return step(previous, active, controls, random, racing, presence, karts);
}

unsigned RaceItems::step(const RaceFrame& previous, unsigned active, std::span<const ItemControl, 12> controls,
                         cpu::Random& random, bool racing, const course::ObjectPresence& presence, KartTick karts) {
    racerCount = std::clamp(previous.racerCount, 1u, 12u);
    activeRacers = active;
    tickHits = log.size();
    spins = {};
    unsigned fresh = 0, lifted = 0;
    for (unsigned racer = 0; racer < holders.size(); ++racer) {
        auto& holder = holders[racer];
        const bool button = controls[racer].button;
        if (button && !holder.button) fresh |= 1u << racer;
        if (!button && holder.button) lifted |= 1u << racer;
        holder.button = button;
        // The throw direction with its hysteresis (0x80797928).
        const float y = controls[racer].stickY;
        if (y > .6f) holder.forward = true;
        else if (y < .1f) holder.forward = false;
        if (y < -.6f) holder.backward = true;
        else if (y > -.1f) holder.backward = false;
    }
    // The object update runs on every simulated update. Karts test the boxes from their poses
    // before this tick's move once the race is on.
    if (boxesOn) crates.update();
    if (!racing) {
        for (unsigned racer = 0; racer < holders.size(); ++racer) drives[racer] = {};
        carry(previous);
        return 0;
    }
    if (!started)
        timers = lockout, started = true;
    else
        for (int& timer : timers) timer -= timer > 0;
    ++clock;
    ageStatus();
    passClouds(karts.contacts, karts.cloudless);

    // Each kart against the boxes from its pose before this tick's move.
    for (unsigned racer = 0; racer < holders.size() && boxesOn; ++racer) {
        if (!(active >> racer & 1)) continue;
        const auto& kart = previous.racers[racer];
        const auto& pose = kart.pose;
        const Vec3 origin{pose[3], pose[7], pose[11]};
        // A bullet ignores boxes. Mega and shrunk karts reach with their scaled hull.
        if (statuses[racer].bullet) continue;
        const float scale = kartSize(racer);
        float extent = 0;
        for (const Vec3 p : hullPoints(kart.entry.vehicleId)) extent = std::max(extent, length(p));
        for (auto& box : crates.boxes()) {
            if (!box.collidable() || !presence.collides(box.row, racer)) continue;
            const float reach = (extent + hullMargin) * scale + box.radius;
            const Vec3 apart = box.center - origin;
            if (dot(apart, apart) > reach * reach) continue;
            if (hullGap(pose, kart.entry.vehicleId, scale, box.center, box.radius) >= 0) continue;
            box.hit();
            // A full inventory or a spinning roulette still takes the box.
            if (!holders[racer].roulette.spinning && holders[racer].inventory.item == none)
                collect(racer, box, kart.itemRow ? kart.itemRow : kart.place, random);
        }
    }
    // Traffic from the kart object checks, then item objects against the karts, and the star,
    // mega and bullet rams.
    updatePresses();
    for (const auto& hit : karts.traffic)
        if (hit.racer < holders.size() && hit.action >= 0 && (active >> hit.racer & 1))
            courseHit(hit.racer, hit.action, 1, hit.knock, previous.racers[hit.racer].entry.vehicleId >= 18);
    touch(previous, active);
    rams(previous, active);

    // The item manager: release, use, the golden mushroom window, then the roulette.
    unsigned boosts = 0;
    for (unsigned racer = 0; racer < holders.size(); ++racer) {
        auto& holder = holders[racer];
        const bool locked = statuses[racer].action.active() || statuses[racer].bullet;
        const bool press = (fresh & active) >> racer & 1;
        const bool requests = (active >> racer & 1) && !locked;
        if (requests && press && !holder.trail.empty()) {
            release(racer, previous);
        } else if (requests && press && holder.inventory.item != none && !holder.roulette.spinning &&
                   !holder.dropTimer) {
            boosts |= use(racer, previous, active);
        } else if (requests && (lifted >> racer & 1) && holder.releaseOnLift && !holder.trail.empty()) {
            release(racer, previous);
        }
        if (holder.inventory.item == goldenMushroom && holder.goldenTimer && !--holder.goldenTimer)
            holder.inventory = {};
        if (!holder.roulette.spinning) continue;
        const auto next = [&](Item current) {
            auto i = random.below(unsigned(holder.pool.size()));
            if (holder.pool[i] == current && ++i == holder.pool.size()) i = 0;
            return holder.pool[i];
        };
        const Item decided = holder.roulette.decided;
        spins[racer].spun = true;
        if (holder.roulette.update(press && !locked, next)) {
            spins[racer].awarded = decided;
            holder.goldenTimer = 0;
            // A thunder cloud is never held: it forms over the kart at once (ItemHolder_spawnTc).
            if (decided == thunderCloud)
                spawnCloud(racer);
            else
                holder.inventory = {decided, itemCount(decided), none};
        }
    }
    move(previous, active);
    carry(previous);
    updateStatus(previous, active, karts.cloudless);
    sweep();
    return boosts;
}

RaceItems::Equipped RaceItems::equipped(unsigned racer) const {
    const auto& holder = holders.at(racer);
    if (holder.trail.empty()) return {};
    constexpr std::array<Item, objectKinds> single{greenShell, redShell, banana, mushroom, star, blueShell,
                                                   lightning, fakeBox, megaMushroom, bomb, blooper, pow,
                                                   goldenMushroom, bulletBill, thunderCloud};
    return {single[index(objectOf(holder.trailItem))], unsigned(holder.trail.size())};
}

float RaceItems::sizeOf(unsigned racer, const KartStatus& status) const {
    return status.megaScale * (1 + (karts[racer].shrinkScale - 1) * (1 - status.shrinkFactor) / .3f);
}

float RaceItems::kartSize(unsigned racer) const { return sizeOf(racer, statuses[racer]); }

KartStatus RaceItems::moved(unsigned racer) const {
    KartStatus status = statuses.at(racer);
    status.age(karts[racer].megaScale);
    return status;
}

float RaceItems::movedSize(unsigned racer) const { return sizeOf(racer, moved(racer)); }

ItemFrame RaceItems::view() const {
    ItemFrame frame;
    const auto boxes = crates.boxes();
    frame.boxes.reserve(boxes.size());
    for (const auto& box : boxes) {
        auto shown = box.view();
        shown.visible = shown.visible && boxesOn;
        frame.boxes.push_back(shown);
    }
    frame.hits.assign(log.begin() + std::ptrdiff_t(tickHits), log.end());
    frame.roulettes = spins;
    for (const auto& thing : objects) {
        ItemObjectView object;
        object.id = thing.id;
        object.kind = thing.kind;
        object.position = thing.position;
        object.yaw = std::atan2(thing.heading.x, thing.heading.z) * 57.2957795f;
        object.spin = isShellKind(thing.kind) && thing.state != Thing::State::trailing ? float(thing.age) * 24 : 0;
        object.blast = thing.state == Thing::State::blast && thing.entered;
        object.age = float(thing.age);
        if (teams) object.team = std::uint8_t((*teams)[thing.owner] + 1);
        if (thing.kind == ItemObject::pow) object.scale = thing.age < 60 ? 1 + .1f * float(thing.age % 20 < 10) : 1;
        frame.objects.push_back(object);
    }
    for (const auto& cloud : thunder) {
        ItemObjectView object;
        object.id = cloud.id;
        object.kind = ItemObject::cloud;
        object.position = cloud.position;
        frame.objects.push_back(object);
    }
    for (unsigned i = 0; i < holders.size(); ++i) {
        const auto& status = statuses[i];
        auto& look = frame.status[i];
        look.scale = kartSize(i);
        look.star = status.star > 0;
        look.bullet = status.bullet;
        look.ink = status.ink > 0;
        look.cloud = hasCloud(i);
        look.spin = drives[i].action.spin;
        look.flip = drives[i].action.flip;
        look.pressY = status.press.y;
        frame.racers[i] = holders[i].inventory;
        if (const auto& roulette = holders[i].roulette; roulette.spinning) {
            frame.racers[i].shown = roulette.shown;
            frame.racers[i].previous = roulette.previous;
            frame.racers[i].reel = roulette.accumulator;
        }
    }
    return frame;
}

}  // namespace native::race
