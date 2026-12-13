#include "race_items.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <stdexcept>

#include "race_frame.hpp"
#include "rank_manager.hpp"

namespace native::race {
namespace {

using enum Item;
using Row = std::array<std::uint8_t, itemKinds>;

constexpr unsigned index(Item item) { return static_cast<unsigned>(item); }

// ItemObj kinds (0x809C36A0) share draw limits: live, held and pending objects of a kind must
// stay below its limit.
constexpr std::array<std::uint8_t, itemKinds> objectKind{0, 1, 2, 7, 3, 3, 9, 5, 6, 4, 12, 8, 10, 11, 14, 13, 0, 1, 2};
constexpr std::array<std::uint8_t, 15> drawLimit{12, 8, 16, 12, 3, 1, 1, 6, 2, 3, 1, 1, 2, 1, 1};
// ItemSlotData+0x34 to +0x40: set at GO, then counting down. Lightning, blooper and POW restart on use.
constexpr std::array<int, 4> lockout{1800, 1800, 900, 1200};
constexpr int lockedBy(unsigned kind) { return kind == 6 ? 0 : kind == 5 ? 1 : kind == 10 ? 2 : kind == 11 ? 3 : -1; }
constexpr unsigned goldenFrames = 450;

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

std::uint16_t word(std::span<const std::uint8_t> data, std::size_t at) {
    return std::uint16_t(data[at] << 8 | data[at + 1]);
}

// ObjFlow.bin rows are 0x74 bytes: the identifier, then the sphere shape 1 at +0x6a and its radius at +0x6c.
float flowRadius(std::span<const std::uint8_t> flow) {
    const std::size_t count = flow.size() >= 2 ? word(flow, 0) : 0;
    if (flow.size() < 2 + 0x74 * count) throw std::runtime_error("Truncated ObjFlow.bin");
    for (std::size_t i = 0; i < count; ++i) {
        const auto row = 2 + 0x74 * i;
        if (word(flow, row) == 101 && word(flow, row + 0x6a) == 1) return float(word(flow, row + 0x6c));
    }
    throw std::runtime_error("ObjFlow.bin has no item box sphere");
}

}  // namespace

unsigned itemCount(Item item) {
    return item == tripleMushroom || item == tripleGreen || item == tripleRed || item == tripleBanana ? 3 : 1;
}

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

ItemBox ItemBox::place(const CourseObject& object, float flowRadius) {
    ItemBox box;
    box.center = object.position + Vec3{0, 180 + float(std::bit_cast<std::int16_t>(object.settings[6])), 0};
    box.radius = flowRadius * .9f;
    const unsigned variant = object.settings[5];
    box.delay = variant == 4 || variant == 5 ? 600 : variant == 6 ? 900 : 150;
    box.fast = variant >= 2 && variant <= 4;
    box.humanRow = object.settings[1];
    box.cpuRow = object.settings[2];
    return box;
}

void ItemBox::update() {
    if (!active) {
        if (counter == delay)
            active = true, counter = 0;
        else
            ++counter;
    } else if (counter < settled) {
        ++counter;
    }
}

ItemBoxView ItemBox::view() const {
    ItemBoxView view;
    view.visible = active ? counter >= 1 : counter == 0;
    if (active && counter >= 1 && counter < settled) {
        // The returning box grows past full size and bounces once, peaking on counter 12.
        const float d = float(counter) - 12;
        const float grow = counter <= 12 ? 1.2f * (1 - d * d / 121) : 1.2f - .2f * d * d / 36;
        view.scale = .9f * (.01f + grow);
        const float half = counter <= 12 ? 7.f : 6.f;
        view.lift = std::max(0.f, 45 * (1 - d * d / (half * half)));
    }
    return view;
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

bool RaceItems::itemBox(const CourseObject& object) { return object.id == 101 && (object.presence & 1); }

RaceItems::RaceItems(const CourseRoute& route, std::span<const std::uint8_t> itemSlot,
                     std::span<const std::uint8_t> objFlow, bool retroMode, ItemRules rules)
    : retro(retroMode), boxesOn(rules.boxes) {
    // Byte 0 counts the tables. Each has places and items, then its weights item by item.
    std::size_t at = 1;
    if (itemSlot.empty() || itemSlot[0] < tables.size()) throw std::runtime_error("Invalid ItemSlot.bin");
    for (auto& table : tables) {
        if (itemSlot.size() < at + 2) throw std::runtime_error("Truncated ItemSlot.bin");
        const unsigned places = itemSlot[at], items = itemSlot[at + 1];
        at += 2;
        if (items != itemKinds || places < 12 || itemSlot.size() < at + places * items)
            throw std::runtime_error("Invalid ItemSlot.bin table");
        table.resize(places);
        for (unsigned item = 0; item < items; ++item)
            for (auto& row : table) row[item] = itemSlot[at++];
    }
    bool found = false;
    float radius = 0;
    for (const auto& object : route.objects) {
        if (!itemBox(object)) continue;
        if (!found) radius = flowRadius(objFlow), found = true;
        crates.push_back(ItemBox::place(object, radius));
    }
    for (unsigned racer = 0; racer < holders.size(); ++racer)
        if (rules.tripleMushrooms >> racer & 1) holders[racer].inventory = {tripleMushroom, 3, none};
}

Item RaceItems::draw(const Row& weights, cpu::Random& random) const {
    // ItemSlotData_decideItem (0x807BB42C) without mega, star or bullet riders and without live
    // item objects, so the triples stay available.
    std::array<unsigned, drawLimit.size()> inPlay{};
    for (const auto& holder : holders) {
        if (holder.inventory.item != none) inPlay[objectKind[index(holder.inventory.item)]] += holder.inventory.count;
        if (holder.roulette.spinning) inPlay[objectKind[index(holder.roulette.decided)]] += itemCount(holder.roulette.decided);
    }
    std::array<std::uint16_t, itemKinds> allowed{};
    for (unsigned item = 0; item < itemKinds; ++item) {
        const unsigned kind = objectKind[item];
        const int timer = lockedBy(kind);
        if ((timer < 0 || timers[timer] <= 0) && inPlay[kind] < drawLimit[kind]) allowed[item] = weights[item];
    }
    return drawItem(allowed, random);
}

void RaceItems::collect(unsigned racer, const ItemBox& box, unsigned place, cpu::Random& random) {
    auto& holder = holders[racer];
    const unsigned setting = racer == 0 ? box.humanRow : box.cpuRow;
    const bool special = setting >= 1 && setting <= tables[5].size();
    const auto& table = tables[special ? 5 : racer == 0 ? 0 : 1];
    const Row& weights = table[special ? setting - 1 : std::clamp(place, 1u, 12u) - 1];
    const Item decided = draw(weights, random);
    // The roulette shows the items of the drawn row for special boxes and in Retro Rewind,
    // otherwise every item of the table (0x807BAD20, 0x807BB8D0).
    holder.pool.clear();
    const bool byRow = special || retro || setting == 255;
    for (unsigned item = 0; item < itemKinds; ++item)
        if (byRow ? weights[item] != 0 : std::ranges::any_of(table, [&](const Row& row) { return row[item] != 0; }))
            holder.pool.push_back(Item(item));
    if (holder.pool.empty()) holder.pool.push_back(mushroom);
    auto first = holder.pool[random.below(unsigned(holder.pool.size()))];
    holder.roulette.start(decided, first, box.fast);
}

unsigned RaceItems::use(unsigned racer) {
    auto& holder = holders[racer];
    auto& inventory = holder.inventory;
    const Item item = inventory.item;
    const int timer = lockedBy(objectKind[index(item)]);
    if (timer == 0 || timer >= 2) timers[timer] = lockout[timer];
    if (item == goldenMushroom) {
        // Boosts on each press until its window closes in the inventory tick.
        if (!holder.goldenTimer) holder.goldenTimer = goldenFrames;
        return 1u << racer;
    }
    // Other items have no effect yet: they are spent without spawning their objects.
    if (--inventory.count == 0) inventory = {};
    return item == mushroom || item == tripleMushroom ? 1u << racer : 0;
}

unsigned RaceItems::step(const RaceFrame& previous, unsigned active, unsigned buttons, cpu::Random& random,
                         bool racing) {
    unsigned fresh = 0;
    for (unsigned racer = 0; racer < holders.size(); ++racer) {
        const bool button = buttons >> racer & 1;
        if (button && !holders[racer].button) fresh |= 1u << racer;
        holders[racer].button = button;
    }
    if (!racing) return 0;
    if (!started)
        timers = lockout, started = true;
    else
        for (int& timer : timers) timer -= timer > 0;

    // Object updates, then each kart against the boxes from its pose before this tick's move.
    if (boxesOn)
        for (auto& box : crates) box.update();
    for (unsigned racer = 0; racer < holders.size() && boxesOn; ++racer) {
        if (!(active >> racer & 1)) continue;
        const auto& kart = previous.racers[racer];
        const auto& pose = kart.pose;
        const Vec3 origin{pose[3], pose[7], pose[11]};
        float extent = 0;
        for (const Vec3 p : hullPoints(kart.entry.vehicleId)) extent = std::max(extent, length(p));
        for (auto& box : crates) {
            if (!box.collidable()) continue;
            const float reach = extent + hullMargin + box.radius;
            const Vec3 apart = box.center - origin;
            if (dot(apart, apart) > reach * reach) continue;
            if (hullGap(pose, kart.entry.vehicleId, 1, box.center, box.radius) >= 0) continue;
            box.hit();
            // A full inventory or a spinning roulette still takes the box.
            if (!holders[racer].roulette.spinning && holders[racer].inventory.item == none)
                collect(racer, box, kart.place, random);
        }
    }

    // The item manager: use, the golden mushroom window, then the roulette.
    unsigned boosts = 0;
    for (unsigned racer = 0; racer < holders.size(); ++racer) {
        auto& holder = holders[racer];
        const bool press = (fresh & active) >> racer & 1;
        if (press && holder.inventory.item != none && !holder.roulette.spinning) boosts |= use(racer);
        if (holder.inventory.item == goldenMushroom && holder.goldenTimer && !--holder.goldenTimer)
            holder.inventory = {};
        if (!holder.roulette.spinning) continue;
        const auto next = [&](Item current) {
            auto i = random.below(unsigned(holder.pool.size()));
            if (holder.pool[i] == current && ++i == holder.pool.size()) i = 0;
            return holder.pool[i];
        };
        const Item decided = holder.roulette.decided;
        if (holder.roulette.update(press, next)) {
            holder.inventory = {decided, itemCount(decided), none};
            holder.goldenTimer = 0;
        }
    }
    return boosts;
}

ItemFrame RaceItems::view() const {
    ItemFrame frame;
    frame.boxes.reserve(crates.size());
    for (const auto& box : crates) frame.boxes.push_back(boxesOn ? box.view() : ItemBoxView{.visible = false});
    for (unsigned i = 0; i < holders.size(); ++i) {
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
