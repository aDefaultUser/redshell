#include "item_effects.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string_view>
#include <numbers>

#include "course_physics.hpp"
#include "physics_math.hpp"
#include "race_frame.hpp"
#include "race_items.hpp"

namespace native::race {
namespace {

using enum Item;
using State = RaceItems::Thing::State;
constexpr unsigned index(Item item) { return static_cast<unsigned>(item); }
constexpr unsigned index(ItemObject kind) { return static_cast<unsigned>(kind); }
constexpr float radians = std::numbers::pi_v<float> / 180;

// ItemProperties (0x809C36A0, 0x1c bytes per item): the object kind and the hold mode.
constexpr std::array<std::uint8_t, itemKinds> objectKind{0, 1, 2, 7, 3, 3, 9, 5, 6, 4, 12, 8, 10, 11, 14, 13, 0, 1, 2};
constexpr std::array<std::uint8_t, itemKinds> holds{1, 1, 1, 1, 0, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 3, 3, 2};

// ItemObj properties (table__Q24Item8ItemData, 0x74 bytes per kind, copied from 0x808A5D40 and
// the other sources in initItemObjProperties 0x80790AFC): +0x40 is the kart contact radius at
// scale 1 (fixScale 0x8079ED4C writes it to ItemObj+0xb8), +0x38 the course radius and +0x48 the
// fall acceleration.
struct ObjectProperties {
    float hit, course, gravity;
};
constexpr std::array<ObjectProperties, objectKinds> properties{{
    {34, 31, 2.1f}, {34, 31, 2.1f}, {29, 31, 2}, {33, 27, 2.2f}, {33, 27, 2.5f}, {29, 25, 1},  {33, 27, 2.2f},
    {58, 72, 2.5f}, {33, 27, 2.2f}, {29, 41, 2.2f}, {33, 27, .4f}, {29, 27, 1}, {33, 27, 2.2f}, {33, 27, 2.1f},
    {0, 0, .5f},
}};

// Status durations, in updates.
constexpr unsigned starFrames = 450;     // sRam808B5AB8 (PlayerSub10_activateStar)
constexpr unsigned megaFrames = 450;     // 0x808B59C4 (PlayerSub10_activateMega)
constexpr unsigned inkFrames = 450;      // 0x808B5BB4 (PlayerSub10_applyInk)
// KartKiller: the update limit, the earliest update an early end may start on, and the updates
// an end takes (0x808B6828, 0x808B682A, 0x808B6840).
constexpr unsigned bulletLimit = 480, bulletEarly = 180, bulletClosing = 70;
// The places a bullet must gain for an early end, by field size (0x80891FB0).
constexpr std::array<int, 12> bulletGain{1, 1, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5};
// A target point's radius: its ITPT scale times 50, kept within 700 to 1000 (0x8088FA20,
// 0x808B6860, 0x808B685C).
constexpr float bulletReach = 50, bulletNear = 700, bulletFar = 1000;
// Lightning shrink by place among the racers (0x80891A20, read in 0x80580438), plus 72.
constexpr std::array<std::int16_t, 12> shrinkByPlace{690, 645, 600, 555, 510, 450, 390, 330, 270, 210, 150, 90};
constexpr unsigned shrinkExtra = 72;
// The thunder cloud's strike (0x805805EC) shrinks for 612 updates.
constexpr unsigned cloudShrink = 612;
// A cloud passes on from its 6th update after the award and 45 updates after each pass
// (0x807AF234, 0x807B1108), while its elapsed count is below 598 and it has passed fewer than 255
// times (0x807B0B4C). A pass brings elapsed back to at most 480. A holder that is or becomes
// cloudless loses the cloud once it is more than 30 updates old (0x807AF76C).
constexpr int cloudFirstWait = 5, cloudPassWait = 45;
constexpr unsigned cloudPassLimit = 598, cloudMaxPasses = 255, cloudPassElapsed = 480, cloudGuardAge = 30;
// KartMove+0x178 steps (0x80580998) and KartMove+0x17c steps (0x80580DC0).
constexpr float shrinkDown = .03f, shrinkUp = .05f, shrinkFloor = .7f, megaGrow = .02f, megaShrink = .1f;

// Object motion. Thrown speeds come from the object code: green 85 forward and 50 backward,
// cruising at 105 (0x808A5DB8..C0); red the same with homing; banana 85 out and 40 up
// (0x808A53FC); fake box 70 and 45 (0x808A5758); blue shell 130 (0x808A5C24). The approach to
// cruising speed, the bomb's arc and fuse, the blue shell's dive and the orbit are approximations.
constexpr float greenCruise = 105, shellForward = 85, shellBackward = 50, blueCruise = 130;
constexpr float bananaOut = 85, bananaUp = 40, fakeOut = 70, fakeUp = 45;
constexpr unsigned shellLife = 1500;  // fn_1_29E8B0 drives while age < 0x5dd
constexpr unsigned bombFuse = 180;
constexpr float blueLock = 800;
// Bomb and blue shell blasts (enter 0x807A45E0 and 0x807AE180, update 0x807A4734 and 0x807AE34C).
// A blast's update count is 0 on the update that enters it. Every update, that one included, its
// scale grows by 3.12 to at most 36 (expandScaleFactor 0x8079ED1C with 0x808A54F8 and 0x808A5BA8)
// and its kart contact radius becomes the scale times the kind's 29 (fixScale 0x8079ED4C). From
// update 30 a contact spins instead (0x805731C8, 0x805731B0 read the byte set then), update 42
// removes its collision (removeBoxCol 0x8079EECC) and update 86 the object.
constexpr float burstGrowth = 3.12f, burstCap = 36;
constexpr unsigned burstSpins = 30, burstQuiet = 42, burstLast = 85;
// The scale a blast grows from: the object's own, which reaches ItemData +0x44 on the kart, 1.3
// for a bomb (0x808A54C8) and 1 for a blue shell (0x808A5B78). Growing in is not modeled.
constexpr float restScale(ItemObject kind) { return kind == ItemObject::bomb ? 1.3f : 1.f; }
constexpr float orbitRadius = 150, orbitRate = .12f;
constexpr unsigned ownerGrace = 25, objectCap = 30;
// A mushroom POW wave reaches the racers ahead after its shakes. Inferred timing.
constexpr unsigned powDelay = 60;

float dist2(Vec3 a, Vec3 b) { return dot(a - b, a - b); }
Vec3 column(const std::array<float, 12>& m, unsigned c) { return {m[c], m[4 + c], m[8 + c]}; }
Vec3 origin(const std::array<float, 12>& m) { return {m[3], m[7], m[11]}; }
course::Position3 point(Vec3 v) { return {v.x, v.y, v.z}; }
Vec3 vector(course::Position3 p) { return {p[0], p[1], p[2]}; }
Vec3 flat(Vec3 v) { return normalized(Vec3{v.x, 0, v.z}); }

bool isShell(ItemObject kind) {
    return kind == ItemObject::greenShell || kind == ItemObject::redShell || kind == ItemObject::blueShell;
}
bool isStill(ItemObject kind) {
    return kind == ItemObject::banana || kind == ItemObject::fakeBox || kind == ItemObject::bomb;
}

}  // namespace

unsigned itemCount(Item item) {
    return item == tripleMushroom || item == tripleGreen || item == tripleRed || item == tripleBanana ? 3 : 1;
}
ItemObject objectOf(Item item) { return ItemObject(objectKind.at(index(item))); }
unsigned holdMode(Item item) { return index(item) < itemKinds ? holds[index(item)] : 0; }

const std::array<ActionParams, action::count> actionParams{{
    {.98f, .98f, 1}, {.98f, .98f, 2}, {.96f, .96f, 4}, {0, .96f, 4}, {0, .98f, 4}, {0, .96f, 4}, {0, .96f, 4},
    {0, 0, 6},       {0, .99f, 6},    {.98f, .98f, 3}, {.98f, .98f, 3}, {1, 1, 5},     {0, 0, 3},     {0, 0, 3},
    {0, 0, 3},       {.98f, .98f, 3}, {0, 0, 3},       {.98f, .98f, 3}, {.96f, .96f, 3},
}};
const std::array<RotationParams, 5> rotationParams{{
    {10, 1.5f, .9f, .005f, .6f, 360},
    {11, 1.5f, .9f, .0028f, .7f, 720},
    {11, 1.5f, .9f, .0028f, .8f, 1080},
    {7, 1.5f, .9f, .005f, .6f, 450},
    {9, 1.5f, .9f, .0028f, .7f, 810},
}};

// ---------------------------------------------------------------- KartAction

namespace {
enum class Shape { spin, launch, blast, crush, none };
struct ActionShape {
    Shape shape;
    int curve;         // rotationParams entry
    float hop, knock;  // vertical and sideways push on the first update (0x805683E0)
    unsigned end;      // last update (launch 100 or 140, crush its duration)
    unsigned press{};  // a crush's press beyond its duration
    float bikeHop{-1};  // a bike's hop where the start function gives one (0x80568794), else hop
};
// Start functions 0x808B4D48 and update functions 0x808B4E20, twelve bytes per action.
constexpr std::array<ActionShape, action::count> shapes{{
    {Shape::spin, 0, 0, 0, 0},       {Shape::spin, 1, 0, 0, 0},       {Shape::launch, 3, 30, 0, 100},
    {Shape::launch, 3, 30, 25, 100}, {Shape::launch, 4, 30, 25, 140}, {Shape::launch, 3, 40, 13, 100, 0, 45},
    {Shape::launch, 4, 30, 25, 140}, {Shape::blast, -1, 60, 0, 121},  {Shape::blast, -1, 60, -20, 121},
    {Shape::spin, 1, 0, 0, 0},       {Shape::spin, 1, 0, 0, 0},       {Shape::spin, 2, 20, 0, 0},
    // Crush starts 0x80569774, 0x80569818, 0x80569978 and 0x805698BC set the duration (+0xc8)
    // and press for it plus 0x1e0, or plus 0xf0 for action 14.
    {Shape::crush, -1, 0, 0, 90, 480}, {Shape::crush, -1, 0, 0, 20, 480}, {Shape::crush, -1, 0, 0, 30, 240},
    {Shape::spin, 0, 0, 0, 0},         {Shape::crush, -1, 0, 0, 160, 480}, {Shape::spin, 1, 0, 0, 0},
    {Shape::spin, 1, 0, 0, 0},
}};
}  // namespace

bool KartAction::start(int id, float side, Vec3 knock, bool bike, ActionGate gate) {
    if (id < 0 || id >= action::count || gate == ActionGate::closed) return false;
    // PlayerSub14_update (0x805675DC): a running action keeps going unless the new one ranks
    // higher, and in a battle whatever its rank.
    if (id_ >= 0 && (gate == ActionGate::battle ||
                     actionParams[std::size_t(id)].priority <= actionParams[std::size_t(id_)].priority))
        return false;
    *this = {};
    id_ = id;
    side_ = side < 0 ? -1.f : 1.f;
    knock_ = knock;
    bike_ = bike;
    const auto& shape = shapes[std::size_t(id)];
    curve_ = shape.curve;
    duration_ = shape.end;
    if (curve_ >= 0) rate_ = rotationParams[std::size_t(curve_)].rate;
    pending_ = actionParams[std::size_t(id)].start;
    return true;
}

Vec3 knockDirection(Vec3 push, Vec3 speed, Vec3 up) {
    constexpr Vec3 worldUp{0, 1, 0};  // RKSystem_ey
    constexpr float epsilon = 1.1920929e-7f;  // 0x8089161C
    // EGG::Vector3f::normalise (0x80243ADC), and VEC3_perpInPlane (0x805AE9EC) with it.
    const auto unit = [](Vec3 v) {
        const float n = course::math::root(dot(v, v));
        return n > 0 ? v * (1 / n) : v;
    };
    const auto inPlane = [&](Vec3 v) {
        return std::abs(dot(up, v)) == 1 ? Vec3{} : unit(cross(cross(up, v), up));
    };
    Vec3 side = inPlane(unit(push));
    if (dot(side, side) <= epsilon) side = worldUp;
    const float sign = cross(speed, side).y > 0 ? 1.f : -1.f;
    const Vec3 knock = inPlane(unit(cross(worldUp, speed)));
    return dot(knock, knock) > epsilon ? knock * sign : worldUp;
}

ActionStep KartAction::update(bool grounded) {
    ActionStep step;
    if (id_ < 0) return step;
    const auto& params = actionParams[std::size_t(id_)];
    const auto& shape = shapes[std::size_t(id_)];
    step.locked = true;
    step.speedScale = (started_ ? 1.f : pending_) * params.each;
    if (!started_) {
        started_ = true;
        step.began = true;
        step.endsDrift = params.start == 0;
        const float hop = bike_ && shape.bikeHop >= 0 ? shape.bikeHop : shape.hop;
        step.push = Vec3{0, hop, 0} + knock_ * shape.knock;
        step.replaceVertical = shape.shape == Shape::blast;
    }
    ++frame_;
    bool done = false;
    // Rotation curves: steady rate until slowFrom of the final angle, then a decaying rate
    // (0x80568204, 0x80568AA8).
    const auto turn = [&] {
        const auto& curve = rotationParams[std::size_t(curve_)];
        if (curve.final * curve.slowFrom < angle_) {
            rate_ = std::max(rate_ * factor_, curve.minimum);
            factor_ = std::max(factor_ - curve.factorStep, curve.factorFloor);
        }
        angle_ += rate_;
        if (angle_ > curve.final) {
            angle_ = curve.final;
            return true;
        }
        return false;
    };
    switch (shape.shape) {
        case Shape::spin:
            done = turn();
            step.spin = angle_ * side_;
            break;
        case Shape::launch: {
            // The flip stops once a whole turn is done and the kart is down again; it then ends
            // with the update count.
            if (!landed_) {
                turn();
                const float whole = curve_ == 4 ? 720.f : 360.f;
                if (angle_ >= whole && grounded) landed_ = true;
            }
            step.flip = landed_ ? 0 : angle_ * side_;
            done = frame_ >= duration_;
            break;
        }
        case Shape::blast: {
            // 0x805692B4: the turn starts at 22 per update and slows by 0.971 to a full 720.
            if (angle_ < 720) {
                if (rate_ == 0) rate_ = 22;
                angle_ = std::min(720.f, angle_ + rate_);
                if (rate_ > 1) rate_ *= .971f;
            }
            step.flip = angle_ >= 720 ? 0 : angle_ * side_;
            done = frame_ >= duration_ || (grounded && frame_ > 60 && angle_ >= 720);
            break;
        }
        case Shape::crush:
            step.noRise = true;
            done = frame_ > duration_;
            break;
        case Shape::none:
            done = true;
            break;
    }
    if (done) id_ = -1;
    return step;
}

// ---------------------------------------------------------------- press

namespace {

// Big-endian reads that return 0 past the end, so a malformed file reads as missing.
struct Bytes {
    std::span<const std::uint8_t> data;
    std::uint32_t word(std::size_t at) const {
        if (at + 4 > data.size()) return 0;
        return std::uint32_t(data[at]) << 24 | std::uint32_t(data[at + 1]) << 16 | std::uint32_t(data[at + 2]) << 8 |
               data[at + 3];
    }
    std::uint16_t half(std::size_t at) const {
        return at + 2 > data.size() ? 0 : std::uint16_t(data[at] << 8 | data[at + 1]);
    }
    float real(std::size_t at) const {
        const std::uint32_t bits = word(at);
        float value;
        std::memcpy(&value, &bits, sizeof value);
        return value;
    }
    std::string_view name(std::size_t at) const {
        if (at >= data.size()) return {};
        const auto* begin = reinterpret_cast<const char*>(data.data() + at);
        return {begin, ::strnlen(begin, data.size() - at)};
    }
    // A BRRES dictionary: the data offset of the entry with this name, or 0.
    std::size_t find(std::size_t dict, std::string_view wanted) const {
        const unsigned count = std::min(word(dict + 4), 4096u);
        for (unsigned i = 1; i <= count; ++i) {
            const std::size_t entry = dict + 8 + 16 * std::size_t(i);
            if (name(dict + word(entry + 8)) == wanted) return dict + word(entry + 12);
        }
        return 0;
    }
};

struct Key {
    float frame, value, tangent;
};

// CHR0 Hermite keys in the order the model clips sample them (object_model.cpp).
float sampleKeys(std::span<const Key> keys, float frame) {
    if (frame <= keys.front().frame) return keys.front().value;
    if (frame >= keys.back().frame) return keys.back().value;
    const auto next = std::upper_bound(keys.begin(), keys.end(), frame, [](float t, const Key& k) { return t < k.frame; });
    const auto& a = next[-1];
    const auto& b = *next;
    const float dt = frame - a.frame, span = b.frame - a.frame;
    if (span <= 0) return b.value;
    const float t = dt / span, u = t - 1.f;
    const float slope = u * a.tangent + t * b.tangent;
    const float blend = (2.f * t - 3.f) * (a.value - b.value);
    return a.value + t * (t * blend) + (dt * u) * slope;
}

}  // namespace

std::vector<float> pressRecovery(std::span<const std::uint8_t> brres) {
    const Bytes file{brres};
    if (file.word(0) != 0x62726573) return {};  // "bres"
    const std::size_t root = file.half(12);
    const std::size_t folder = file.find(root + 8, "AnmChr(NW4R)");
    const std::size_t clip = folder ? file.find(folder, "press_scale_up") : 0;
    if (!clip || file.word(clip) != 0x43485230 || file.word(clip + 8) != 5) return {};
    const unsigned frames = file.half(clip + 32);
    const std::size_t nodes = clip + file.word(clip + 16);
    if (frames == 0 || frames > 4096 || file.word(nodes + 4) == 0) return {};
    const std::size_t node = nodes + file.word(nodes + 8 + 16 + 12);
    const std::uint32_t flags = file.word(node + 4);
    // Bit 22 stores scale, bit 4 a single isotropic value, bits 13 to 15 constant components and
    // bits 25 and 26 the key format. Y is the second scale field.
    if (!(flags & 1u << 22)) return {};
    const std::size_t field = node + 8 + (flags & 16 ? 0 : 4);
    std::vector<Key> keys;
    const unsigned format = flags >> 25 & 3;
    if (!format || flags & (1u << (flags & 16 ? 13 : 14))) {
        keys.push_back({0, file.real(field), 0});
    } else {
        const std::size_t at = node + file.word(field);
        const unsigned count = file.half(at);
        if (!count || count > 4096) return {};
        const float step = file.real(at + 8), base = file.real(at + 12);
        for (unsigned i = 0; i < count; ++i) {
            if (format == 1) {
                const std::uint32_t packed = file.word(at + 16 + 4 * std::size_t(i));
                int slope = int(packed & 0xfff);
                if (slope >= 2048) slope -= 4096;
                keys.push_back({float(packed >> 24), std::fma(step, float(packed >> 12 & 0xfff), base), float(slope) / 32});
            } else if (format == 2) {
                const std::size_t k = at + 16 + 6 * std::size_t(i);
                keys.push_back({float(std::int16_t(file.half(k))) / 32, std::fma(step, float(file.half(k + 2)), base),
                                float(std::int16_t(file.half(k + 4))) / 256});
            } else {
                const std::size_t k = at + 8 + 12 * std::size_t(i);
                keys.push_back({file.real(k), file.real(k + 4), file.real(k + 8)});
            }
        }
        std::stable_sort(keys.begin(), keys.end(), [](const Key& a, const Key& b) { return a.frame < b.frame; });
    }
    for (const auto& key : keys)
        if (!std::isfinite(key.frame) || !std::isfinite(key.value) || !std::isfinite(key.tangent)) return {};
    std::vector<float> samples(frames + 1);
    for (unsigned frame = 0; frame <= frames; ++frame) samples[frame] = sampleKeys(keys, float(frame));
    return samples;
}

// ---------------------------------------------------------------- RaceItems effects

// The counter (0x80580F9C) runs in the kart update ahead of the scale controller (0x8056B218), so
// a release shows the first recovery frame at once while a new press only shows from the next
// update.
void Press::advance(std::span<const float> recovery) {
    if (remaining && !--remaining) mode = Mode::up, frame = 0;
    if (mode == Mode::down) {
        target -= .2f;
        if (target < .3f) target = .3f, mode = Mode::idle;
    } else if (mode == Mode::up) {
        if (recovery.empty()) {
            target = 1, mode = Mode::idle;
        } else {
            target = recovery[std::min<std::size_t>(frame, recovery.size() - 1)];
            if (++frame >= recovery.size()) mode = Mode::idle;
        }
    }
    y = target;
}

// Each racer's press before the karts touch anything this update.
void RaceItems::updatePresses() {
    for (auto& status : statuses) status.press.advance(recovery);
}

void RaceItems::kartScales(unsigned racer, unsigned vehicle) {
    auto& kart = karts[racer];
    if (kart.vehicle == vehicle + 1) return;
    kart.vehicle = vehicle + 1;
    // kartParam.bin rows are 396 bytes after a count: +0x184 is the mega scale and +0x188 the
    // shrunk scale (KartStats+0x184, read in 0x80580B14).
    constexpr std::size_t row = 396;
    const auto at = [&](std::size_t offset) {
        const std::size_t base = 4 + std::size_t(vehicle) * row + offset;
        if (kartTable.size() < base + 4) return 1.f;
        const std::uint32_t bits = std::uint32_t(kartTable[base]) << 24 | std::uint32_t(kartTable[base + 1]) << 16 |
                                   std::uint32_t(kartTable[base + 2]) << 8 | kartTable[base + 3];
        float value;
        std::memcpy(&value, &bits, sizeof value);
        return std::isfinite(value) && value > 0 ? value : 1.f;
    };
    kart.megaScale = at(0x184);
    kart.shrinkScale = at(0x188);
}

unsigned ItemRoute::next(unsigned point, std::uint8_t lap) const {
    for (const auto& group : groups) {
        if (point < group.start || point >= unsigned(group.start) + group.count) continue;
        if (point + 1 < unsigned(group.start) + group.count) return point + 1;
        std::vector<std::uint8_t> links;
        for (const auto next : group.next) {
            if (next == 255) break;
            if (next < groups.size()) links.push_back(groups[next].start);
        }
        if (links.empty()) return group.next[0] == 255 ? groups.front().start : 0;
        return paths ? paths->open(course::PathGroups::Kind::item, links, lap).front() : links.front();
    }
    return points.empty() ? 0 : (point + 1) % unsigned(points.size());
}

unsigned ItemRoute::previous(unsigned point) const {
    for (const auto& group : groups) {
        if (point < group.start || point >= unsigned(group.start) + group.count) continue;
        if (point > group.start) return point - 1;
        const unsigned link = group.previous[0];
        if (link >= groups.size() || !groups[link].count) return point;
        return groups[link].start + groups[link].count - 1u;
    }
    return point;
}

unsigned ItemRoute::nearest(Vec3 position) const {
    unsigned best = BulletRide::none;
    float closest = 0;
    for (unsigned p = 0; p < points.size(); ++p)
        if (const float d = dist2(points[p].position, position); best == BulletRide::none || d < closest)
            best = p, closest = d;
    return best;
}

// ---------------------------------------------------------------- Bullet Bill

// 0x8059D2D4: a target whose ITPT +0x12, read as a signed 16-bit setting, is positive with units
// digit 1 holds the ride.
void BulletRide::aim(const ItemRoute& route, unsigned target) {
    point = target;
    held = false;
    if (target >= route.points.size()) return;
    const auto& p = route.points[target];
    const auto setting = std::int16_t(p.setting2 << 8 | p.setting3);
    held = setting > 0 && setting % 10 == 1;
}

// 0x8059B7B8: the target place is the start place less the field size's gain, at least 1.
void BulletRide::start(const ItemRoute& route, unsigned at, unsigned place, unsigned racers) {
    *this = {};
    aim(route, at);
    goal = unsigned(std::max(1, int(place) - bulletGain[std::clamp(racers, 1u, 12u) - 1]));
}

bool BulletRide::update(const ItemRoute& route, Vec3 position, std::uint8_t lap, unsigned place, bool cannon) {
    if (point < route.points.size()) {
        // 0x8059C29C: one link per update. A target without a point before it measures its leg
        // from the previous route point (0x8059CE24).
        const auto& target = route.points[point];
        const Vec3 at = target.position;
        const Vec3 leg = at - route.points[before < route.points.size() ? before : route.previous(point)].position;
        // 0x8059CB54: past the plane through the target across the leg, heights left out.
        bool reached = dot(leg, leg) > 0 && leg.z * (position.z - at.z) + leg.x * (position.x - at.x) > 0;
        if (!reached) {
            const float radius = std::clamp(target.scale * bulletReach, bulletNear, bulletFar);
            const float dz = at.z - position.z, dx = at.x - position.x;
            reached = dz * dz + dx * dx < radius * radius;
        }
        if (reached) {
            before = point;
            aim(route, route.next(point, lap));
        }
    }
    // 0x8059CC60
    ++counter;
    if (closing) return counter <= bulletClosing || held;
    const bool early = counter > bulletEarly && (place == 1 || place <= goal);
    if ((counter > bulletLimit || early) && !cannon && !held) closing = true, counter = 0;
    counter = std::min(counter, bulletLimit + 1);
    return true;
}

void RaceItems::spawn(Thing thing) {
    sweep();  // the budget counts live objects only
    thing.id = nextId++;
    objects.push_back(thing);
    // Over the object budget the oldest loose object goes first.
    if (objects.size() > objectCap) {
        const auto oldest = std::ranges::find_if(objects, [](const Thing& t) { return t.state == State::resting; });
        if (oldest != objects.end()) objects.erase(oldest);
    }
}

// ItemHolderPlayerb4_use (0x80791910) for held items: the objects attach to the kart.
void RaceItems::equip(unsigned racer, Item item, const RaceFrame& previous) {
    auto& holder = holders[racer];
    const unsigned mode = holdMode(item);
    const unsigned count = mode >= 2 ? 3 : 1;
    const Vec3 at = origin(previous.racers[racer].pose);
    holder.trail.clear();
    holder.trailItem = item;
    for (unsigned i = 0; i < count; ++i) {
        Thing thing;
        thing.kind = objectOf(item);
        thing.state = mode == 3 ? State::orbiting : State::trailing;
        thing.owner = racer;
        thing.slot = i;
        thing.position = at;
        thing.spin = float(i) * 120;
        spawn(thing);
        holder.trail.push_back(objects.back().id);
    }
    holder.releaseOnLift = mode == 1;
}

// Release one equipped object in the chosen direction.
void RaceItems::release(unsigned racer, const RaceFrame& previous) {
    auto& holder = holders[racer];
    if (holder.trail.empty()) return;
    const auto id = holder.trail.front();
    holder.trail.erase(holder.trail.begin());
    for (unsigned i = 0; i < holder.trail.size(); ++i)
        for (auto& t : objects)
            if (t.id == holder.trail[i]) t.slot = i;
    if (holder.trail.empty()) holder.trailItem = none, holder.releaseOnLift = false;
    settle(racer);
    const auto found = std::ranges::find_if(objects, [&](const Thing& t) { return t.id == id; });
    if (found == objects.end()) return;
    auto& thing = *found;
    const auto& pose = previous.racers[racer].pose;
    const Vec3 forward = flat(column(pose, 2));
    const Vec3 at = origin(pose);
    const float kartSpeed = std::max(0.f, previous.racers[racer].state.speed);
    const bool still = isStill(thing.kind);
    // Shells fly forward unless the stick is held back; still items drop behind unless it is
    // held forward. The blue shell always goes ahead.
    const bool ahead = thing.kind == ItemObject::blueShell || (still ? holder.forward : !holder.backward);
    thing.grace = ownerGrace;
    thing.age = 0;
    thing.grounded = false;
    thing.heading = ahead ? forward : forward * -1.f;
    if (thing.kind == ItemObject::blueShell) {
        thing.state = State::moving;
        thing.speed = blueCruise;
        thing.position = at + forward * 150 + Vec3{0, 150, 0};
        thing.target = -1;
    } else if (isShell(thing.kind)) {
        thing.state = State::moving;
        thing.speed = ahead ? std::max(shellForward, kartSpeed + 20) : shellBackward;
        thing.position = at + thing.heading * 160 + Vec3{0, properties[index(thing.kind)].course, 0};
        thing.velocity = {};
        // A red shell thrown ahead chases the racer one place in front.
        thing.target = -1;
        if (thing.kind == ItemObject::redShell && ahead && battle) {
            float best = 1e30f;
            for (unsigned i = 0; i < racerCount; ++i) {
                if (i == racer || !(activeRacers >> i & 1) || (teams && (*teams)[i] == (*teams)[racer])) continue;
                const Vec3 offset = origin(previous.racers[i].pose) - at;
                if (dot(offset, forward) <= 0) continue;
                if (const float d = dot(offset, offset); d < best) best = d, thing.target = int(i);
            }
        } else if (thing.kind == ItemObject::redShell && ahead) {
            const unsigned place = previous.racers[racer].place;
            for (unsigned i = 0; i < racerCount; ++i)
                if (i != racer && previous.racers[i].place + 1 == place) thing.target = int(i);
        }
    } else if (ahead) {
        thing.state = State::moving;
        const bool fake = thing.kind == ItemObject::fakeBox;
        thing.speed = 0;
        const float out = (fake ? fakeOut : bananaOut) + kartSpeed * .5f;
        thing.velocity = forward * out + Vec3{0, fake ? fakeUp : bananaUp, 0};
        thing.position = at + forward * 150 + Vec3{0, 60, 0};
    } else {
        thing.state = State::moving;
        thing.speed = 0;
        thing.velocity = forward * -10.f;
        thing.position = at - forward * 140 + Vec3{0, 40, 0};
    }
}

// Instant items (ItemProperties hold 0): their use functions in the ItemObj classes.
void RaceItems::instant(unsigned racer, Item item, const RaceFrame& previous, unsigned active) {
    auto& status = statuses[racer];
    const unsigned place = previous.racers[racer].place;
    switch (item) {
        case star:
            // PlayerSub10_activateStar (0x80580268): clears shrink and ink.
            status.star = starFrames;
            status.shrink = 0;
            status.ink = 0;
            break;
        case megaMushroom:
            status.mega = megaFrames;
            status.shrink = 0;
            break;
        case bulletBill: {
            // PlayerSub10_activateBullet (0x805858AC) resets the movement (KartMove vtable +0x2c,
            // 0x805837CC), which also ends a Star, Mega and shrink.
            status.bullet = true;
            status.bulletEnds = false;
            status.star = status.mega = status.shrink = status.ink = 0;
            status.megaScale = status.shrinkFactor = 1;
            const ItemRoute route = itemRoute();
            holders[racer].bullet.start(route, route.nearest(origin(previous.racers[racer].pose)), place, racerCount);
            break;
        }
        case lightning: {
            // activateLightning (0x807B7C20) strikes everyone else.
            for (unsigned i = 0; i < racerCount; ++i) {
                if (i == racer || !(active >> i & 1)) continue;
                auto& other = statuses[i];
                if (other.invincible()) continue;
                ItemHit hit{clock, ItemObject::lightning, racer, i, -1};
                if (other.mega) {
                    // A mega kart only loses its size (0x80580778).
                    other.mega = 0;
                    log.push_back(hit);
                    continue;
                }
                const unsigned rank = std::clamp(previous.racers[i].place, 1u, 12u);
                const unsigned slot = std::min<unsigned>(rank + 11 - std::min(racerCount, 12u), 11);
                other.shrink = std::max<unsigned>(other.shrink, unsigned(shrinkByPlace[slot]) + shrinkExtra);
                hit.action = other.action.start(action::lightning, 1, {}, false, gate) ? action::lightning : -1;
                log.push_back(hit);
                hitHolder(i);
            }
            break;
        }
        case blooper:
            // Ink on the racers ahead.
            for (unsigned i = 0; i < racerCount; ++i) {
                if (i == racer || !(active >> i & 1) || previous.racers[i].place >= place) continue;
                if (statuses[i].invincible()) continue;
                statuses[i].ink = inkFrames;
                log.push_back({clock, ItemObject::blooper, racer, i, -1});
            }
            break;
        case pow: {
            Thing wave;
            wave.kind = ItemObject::pow;
            wave.state = State::resting;
            wave.owner = racer;
            wave.position = origin(previous.racers[racer].pose) + Vec3{0, 300, 0};
            spawn(wave);
            break;
        }
        default:
            break;
    }
}

// Damage while holding (0x80798A30 and 0x80798B28): the trailing objects fall loose, and a heavy
// hit also cancels the roulette and starts losing the inventory. Callers may be inside a pass over
// the objects, so the broken shells are only marked spent.
void RaceItems::hitHolder(unsigned racer) {
    auto& holder = holders[racer];
    const auto trailing = [&](const Thing& t) { return std::ranges::find(holder.trail, t.id) != holder.trail.end(); };
    // Shells break; bananas, fake boxes and bombs fall where they were.
    for (auto& t : objects) {
        if (!trailing(t)) continue;
        if (!isStill(t.kind)) {
            t.state = State::spent;
            continue;
        }
        t.state = State::moving;
        t.age = 0;
        t.velocity = {};
        t.speed = 0;
        t.grace = 0;
    }
    holder.trail.clear();
    holder.trailItem = none;
    holder.releaseOnLift = false;
    settle(racer);
}

// An equipped object that broke or went off leaves its owner's chain.
void RaceItems::detach(const Thing& thing) {
    auto& holder = holders[thing.owner];
    if (std::erase(holder.trail, thing.id) && holder.trail.empty()) holder.trailItem = none;
    settle(thing.owner);
}

// Equipped objects leave the inventory as they go, on the update they go: the count follows the
// chain and the last one empties the slot. The inventory of a racer with nothing equipped
// keeps its own drop timer.
void RaceItems::settle(unsigned racer) {
    auto& holder = holders[racer];
    if (!holder.equipped) return;
    holder.inventory.count = unsigned(holder.trail.size());
    if (holder.trail.empty()) holder.inventory = {}, holder.equipped = false;
}

void RaceItems::sweep() {
    std::erase_if(objects, [](const Thing& t) { return t.state == State::spent; });
}

// ItemObj detonate (bomb 0x807A5F6C, blue shell 0x807AE414): the blast enters on the object's next
// update. From now on its owner may touch it (0x807A5F6C clears the grace bit), and a held bomb is
// no longer held.
void RaceItems::detonate(Thing& thing) {
    if (thing.state == State::blast) return;
    thing.state = State::blast;
    thing.entered = false;
    thing.grace = 0;
    detach(thing);
}

// The blast's own update: the first enters it (0x807A4CDC runs the enter, then the update with
// count 0), the later ones count up first.
void RaceItems::burst(Thing& thing) {
    if (thing.entered) {
        ++thing.age;
    } else {
        thing.entered = true;
        thing.age = 0;
        thing.blastScale = restScale(thing.kind);
    }
    if (thing.blastScale < burstCap) thing.blastScale = std::min(burstCap, thing.blastScale + burstGrowth);
    if (thing.age > burstLast) thing.state = State::spent;
}

// A kart in a blast. Only an action that starts counts as a hit (0x8057257C scores after the start).
void RaceItems::blasted(unsigned victim, int actionId, const Thing& thing) {
    if (statuses[victim].invincible()) return;
    if (react(victim, actionId, 1, {})) log.push_back({clock, thing.kind, thing.owner, victim, actionId});
}

bool RaceItems::damage(unsigned victim, int actionId, ItemObject kind, unsigned owner, float side, Vec3 knock) {
    auto& status = statuses[victim];
    if (status.invincible()) return false;
    // A mega kart shrugs off shells, bananas and fake boxes (0x80573190, 0x8057325C).
    if (status.mega && (kind == ItemObject::greenShell || kind == ItemObject::redShell ||
                        kind == ItemObject::banana || kind == ItemObject::fakeBox))
        return false;
    const bool started = react(victim, actionId, side, knock);
    log.push_back({clock, kind, owner, victim, started ? actionId : -1});
    return true;
}

bool RaceItems::courseHit(unsigned racer, int actionId, float side, Vec3 knock, bool bike) {
    if (racer >= statuses.size() || statuses[racer].invincible()) return false;
    const bool started = react(racer, actionId, side, knock, bike);
    sweep();
    return started;
}

bool RaceItems::react(unsigned victim, int actionId, float side, Vec3 knock, bool bike) {
    auto& status = statuses[victim];
    if (!status.action.start(actionId, side, knock, bike, gate)) return false;
    if (const auto& shape = shapes[std::size_t(actionId)]; shape.press) {
        // 0x80580F28 and 0x8056B060: the counter, and Y restarting from 1 from the next update.
        status.press.remaining = shape.end + shape.press;
        status.press.mode = Press::Mode::down;
        status.press.target = 1;
    }
    // Spins and the shell hop only drop what trails; the rest also empty the inventory.
    const bool light = actionId <= 2 || actionId == 5 || actionId == 9 || actionId == 10 || actionId == 15 ||
                       actionId >= 17;
    hitHolder(victim);
    if (!light) {
        auto& holder = holders[victim];
        holder.roulette = {};
        if (holder.inventory.item != none && holder.inventory.item != thunderCloud && !holder.dropTimer)
            holder.dropTimer = 10;
    }
    return true;
}

void RaceItems::respawn(unsigned racer) {
    auto& holder = holders.at(racer);
    hitHolder(racer);
    holder.inventory = {};
    holder.roulette = {};
    holder.goldenTimer = holder.dropTimer = 0;
    statuses[racer].action.clear();
    // The kart reappears at full height and its next update moves unpressed.
    statuses[racer].press = {};
    drives[racer].pressY = drives[racer].travelScale = 1;
    sweep();
}

// Equipped objects follow the kart: one behind it, a line of three behind, or three circling.
void RaceItems::carry(const RaceFrame& previous) {
    for (auto& cloud : thunder) {
        const auto& pose = previous.racers[cloud.holder].pose;
        cloud.position = origin(pose) + column(pose, 1) * 260.f;
    }
    for (auto& thing : objects) {
        if (thing.state != State::trailing && thing.state != State::orbiting) continue;
        const auto& pose = previous.racers[thing.owner].pose;
        const Vec3 forward = column(pose, 2), up = column(pose, 1), right = column(pose, 0);
        const Vec3 at = origin(pose);
        const float scale = std::max(statuses[thing.owner].megaScale, .5f);
        const float r = properties[index(thing.kind)].course;
        if (thing.state == State::trailing) {
            thing.position = at - forward * ((110 + 2 * r * float(thing.slot)) * scale) + up * r;
        } else {
            thing.spin += orbitRate / radians;
            const float a = thing.spin * radians;
            thing.position = at + (forward * std::cos(a) + right * std::sin(a)) * (orbitRadius * scale) + up * r;
        }
        thing.heading = flat(forward);
    }
}

// Karts against objects (ItemObj_checkPlayerCollision 0x807A14D4 and the kart handlers from
// 0x80573170), using the start-of-tick poses and each kart's object hull. A contact needs the
// kart's reach plus the radius, then the object inside the radius (0x808A5200 adds 0) or touching
// the hull. Other objects resolve at most one contact: a used object is spent and a blue shell
// goes off. A bomb and a blast take every kart they touch, while the kart's action priority keeps
// one kart from being hit twice.
void RaceItems::touch(const RaceFrame& previous, unsigned active) {
    const auto out = [](const Thing& t) {
        return t.state == State::blast || t.state == State::spent || t.kind == ItemObject::pow ||
               t.kind == ItemObject::cloud;
    };
    // A blast touches until its collision goes. One set off but not entered yet still touches as
    // the object it was.
    const auto touches = [&](const Thing& t) {
        return t.state == State::blast ? !t.entered || t.age < burstQuiet : !out(t);
    };
    for (auto& thing : objects) {
        if (!touches(thing)) continue;
        const bool burning = thing.state == State::blast && thing.entered;
        const float radius = properties[index(thing.kind)].hit * (burning ? thing.blastScale : 1.f);
        for (unsigned i = 0; i < racerCount; ++i) {
            if (!(active >> i & 1)) continue;
            const bool ownTrail =
                i == thing.owner && (thing.state == State::trailing || thing.state == State::orbiting);
            if (ownTrail || (i == thing.owner && thing.grace)) continue;
            const auto& kart = previous.racers[i];
            const Vec3 at = origin(kart.pose);
            const float scale = kartSize(i);
            const float apart = dist2(at, thing.position);
            if (apart > (400 * scale + radius) * (400 * scale + radius)) continue;
            if (apart >= radius * radius && hullGap(kart.pose, kart.entry.vehicleId, scale, thing.position, radius) >= 0)
                continue;
            if (thing.kind == ItemObject::bomb || burning) {
                detonate(thing);
                blasted(i, burning && thing.age >= burstSpins ? action::spin : action::explosion, thing);
                continue;
            }
            // A blue shell in flight only stops for its target.
            if (thing.kind == ItemObject::blueShell && thing.target >= 0 && int(i) != thing.target) continue;
            if (thing.kind == ItemObject::blueShell) {
                detonate(thing);
                break;
            }
            // Used up before its effect, which can break the victim's own equipped shells.
            thing.state = State::spent;
            detach(thing);
            const auto side = dot(thing.position - at, column(kart.pose, 0)) > 0 ? -1.f : 1.f;
            const int id = thing.kind == ItemObject::banana ? action::spin : action::shellHit;
            damage(i, id, thing.kind, thing.owner, side);
            break;
        }
    }
    // Shells break on each other and on still items; bombs go off.
    for (auto& p : objects) {
        if (!isShell(p.kind) || p.state != State::moving || p.kind == ItemObject::blueShell) continue;
        for (auto& q : objects) {
            if (&q == &p || out(q) || q.kind == ItemObject::blueShell) continue;
            // Within its owner grace a shell passes the objects still on its owner's kart, such as
            // the rest of a triple, thrown either way and at any kart size.
            const bool sibling = q.owner == p.owner && (q.state == State::trailing || q.state == State::orbiting);
            if (p.grace && sibling) continue;
            const float reach = properties[index(p.kind)].hit + properties[index(q.kind)].hit;
            if (dist2(p.position, q.position) > reach * reach) continue;
            p.state = State::spent;
            if (q.kind == ItemObject::bomb) {
                detonate(q);
            } else {
                q.state = State::spent;
                detach(q);
            }
            break;
        }
    }
    sweep();
}

// Loose objects move once per update after the item holders (ItemHolderItem_update 0x80796470).
void RaceItems::move(const RaceFrame& previous, unsigned active) {
    const auto ground = [&](Thing& thing, Vec3 from) {
        if (!physics) return;
        const float r = std::max(10.f, properties[index(thing.kind)].course);
        const auto contact = physics->sphere(point(thing.position), point(from), r,
                                             course::CoursePhysics::floorMask | course::CoursePhysics::wallMask);
        thing.grounded = false;
        if (!contact) return;
        if (contact.types & (1u << 16)) {  // fall boundary
            thing.state = State::spent;
            return;
        }
        if (contact.floorDepth > 0) {
            thing.position += vector(contact.floorNormal) * contact.floorDepth;
            thing.grounded = true;
            if (thing.velocity.y < 0) thing.velocity.y = 0;
        }
        thing.grounded = thing.grounded || contact.floorDepth > 0;
        if (contact.wallDepth > 0) {
            const Vec3 wall = flat(vector(contact.wallNormal));
            thing.position += wall * contact.wallDepth;
            if (thing.kind == ItemObject::redShell && thing.target >= 0) {
                thing.state = State::spent;
            } else if (isShell(thing.kind) && thing.kind != ItemObject::blueShell) {
                // Green shells bounce. Every bounce counts against their life.
                thing.heading = flat(thing.heading - wall * (2 * dot(thing.heading, wall)));
                thing.age += 100;
            } else {
                thing.velocity.x = thing.velocity.z = 0;
            }
        }
    };
    for (auto& thing : objects) {
        if (thing.state == State::spent) continue;
        if (thing.state == State::blast) {
            burst(thing);
            continue;
        }
        ++thing.age;
        if (thing.grace) --thing.grace;
        if (thing.kind == ItemObject::pow) {
            if (thing.age == powDelay) {
                // The wave spins the grounded racers ahead and shakes their items loose.
                const unsigned place = previous.racers[thing.owner].place;
                for (unsigned i = 0; i < racerCount; ++i) {
                    if (i == thing.owner || !(active >> i & 1) || previous.racers[i].place >= place) continue;
                    if (!previous.racers[i].grounded) continue;
                    if (damage(i, action::doubleSpin, ItemObject::pow, thing.owner)) {
                        auto& holder = holders[i];
                        holder.roulette = {};
                        if (holder.inventory.item != none && !holder.dropTimer) holder.dropTimer = 10;
                    }
                }
                thing.state = State::spent;
            }
            continue;
        }
        if (thing.state != State::moving) continue;
        const Vec3 from = thing.position;
        const auto& props = properties[index(thing.kind)];
        if (isShell(thing.kind)) {
            if (thing.age > shellLife) {
                thing.state = State::spent;
                continue;
            }
            if (thing.kind == ItemObject::blueShell) {
                // The leader at the time of flight. It follows the item route high above the road
                // and dives once near.
                for (unsigned i = 0; i < racerCount; ++i)
                    if ((active >> i & 1) && previous.racers[i].place == 1) thing.target = int(i);
            }
            if (thing.speed < (thing.kind == ItemObject::blueShell ? blueCruise : greenCruise)) thing.speed += 1;
            Vec3 aim{};
            bool aiming = false;
            if (thing.target >= 0 && unsigned(thing.target) < racerCount) {
                const Vec3 goal = origin(previous.racers[unsigned(thing.target)].pose);
                const float lock = thing.kind == ItemObject::blueShell ? blueLock : 1500.f;
                // A battle red shell heads straight for its target, also on arenas with item points.
                const bool direct = itemPoints.empty() || (battle && thing.kind == ItemObject::redShell);
                if (direct || dist2(goal, thing.position) < lock * lock) {
                    aim = goal;
                    aiming = true;
                } else {
                    // Follow the item points toward the target.
                    auto& next = thing.point;
                    if (next >= itemPoints.size()) {
                        float best = 1e30f;
                        for (unsigned p = 0; p < itemPoints.size(); ++p) {
                            const float d = dist2(itemPoints[p].position, thing.position);
                            if (d < best) best = d, next = p;
                        }
                    }
                    if (dist2(itemPoints[next].position, thing.position) < 600 * 600)
                        next = (next + 1) % unsigned(itemPoints.size());
                    aim = itemPoints[next].position;
                    aiming = true;
                }
            }
            if (thing.kind == ItemObject::blueShell && thing.target >= 0) {
                // Locked on: it drops straight onto the target and goes off there.
                const Vec3 goal = origin(previous.racers[unsigned(thing.target)].pose) + Vec3{0, 60, 0};
                const Vec3 to = goal - thing.position;
                if (dot(to, to) < blueLock * blueLock) {
                    const float d = length(to);
                    thing.position += d > thing.speed ? to * (thing.speed / d) : to;
                    thing.heading = flat(to);
                    if (d < 120) detonate(thing);
                    continue;
                }
            }
            if (aiming) {
                const Vec3 want = flat(aim - thing.position);
                const float turn = thing.kind == ItemObject::blueShell ? .25f : .15f;
                thing.heading = flat(thing.heading + (want - thing.heading) * turn);
            }
            thing.position += thing.heading * thing.speed;
            if (thing.kind == ItemObject::blueShell) {
                // Until the dive it flies high above the item route.
                const float height = aiming ? aim.y + 600 : thing.position.y;
                thing.position.y += std::clamp(height - thing.position.y, -40.f, 40.f);
                continue;
            }
            const bool wasGrounded = thing.grounded;
            thing.velocity.y -= props.gravity;
            thing.position.y += thing.velocity.y;
            ground(thing, from);
            if (!thing.grounded && wasGrounded && physics) {
                // A driving shell follows the road down a slope instead of hopping off it.
                const float r = props.course;
                const Vec3 probe = thing.position - Vec3{0, 2 * r, 0};
                const auto below = physics->sphere(point(probe), point(probe), r, course::CoursePhysics::floorMask);
                if (below && below.floorDepth > 0) {
                    thing.position = probe + vector(below.floorNormal) * below.floorDepth;
                    thing.velocity.y = 0;
                    thing.grounded = true;
                }
            }
            if (!thing.grounded && thing.velocity.y < -150) thing.state = State::spent;
        } else {
            // Bananas, fake boxes and bombs fly until they land, then rest. In the air they keep
            // 0.97 of their speed along the ground each update (0x808A542C, 0x808A5774 and
            // 0x808A5544, read as drag; inferred).
            thing.velocity.x *= .97f;
            thing.velocity.z *= .97f;
            thing.velocity.y -= props.gravity;
            thing.position += thing.velocity;
            ground(thing, from);
            if (thing.grounded) {
                thing.velocity = {};
                thing.state = State::resting;
            } else if (thing.velocity.y < -200) {
                thing.state = State::spent;
            }
        }
    }
    // A bomb goes off after its fuse wherever it lies. Its fuse is read after its own update
    // (0x807A4DAC), so the blast enters on the next.
    for (auto& thing : objects)
        if (thing.kind == ItemObject::bomb && (thing.state == State::moving || thing.state == State::resting) &&
            thing.age >= bombFuse)
            detonate(thing);
    sweep();
}

// Star, mega and bullet karts ram the others (PlayerSub18_checkPlayerCollision 0x8056F7F0).
void RaceItems::rams(const RaceFrame& previous, unsigned active) {
    for (unsigned a = 0; a < racerCount; ++a) {
        const auto& sa = statuses[a];
        if (!(active >> a & 1) || !(sa.star || sa.mega || sa.bullet)) continue;
        const auto& pa = previous.racers[a].pose;
        for (unsigned b = 0; b < racerCount; ++b) {
            if (a == b || !(active >> b & 1)) continue;
            const auto& sb = statuses[b];
            const int id = sa.bullet && !sb.bullet ? action::bulletRam
                           : sa.star && !sb.star && !sb.bullet ? action::starRam
                           : sa.mega && !sb.mega && !sb.star && !sb.bullet ? action::megaCrush
                                                                           : -1;
            if (id < 0) continue;
            const float reach = 120 * (sa.mega ? sa.megaScale : 1.f) + 120;
            const auto& pb = previous.racers[b].pose;
            if (dist2(origin(pa), origin(pb)) > reach * reach) continue;
            const Vec3 away = flat(origin(pb) - origin(pa));
            const float side = dot(away, column(pb, 0)) > 0 ? 1.f : -1.f;
            const auto kind = sa.bullet ? ItemObject::bullet : sa.star ? ItemObject::star : ItemObject::mega;
            if (statuses[b].action.active() && statuses[b].action.id() == id) continue;
            damage(b, id, kind, a, side, away);
        }
    }
}

// ---------------------------------------------------------------- thunder cloud

void RaceItems::spawnCloud(unsigned racer) {
    Cloud cloud;
    cloud.id = nextId++;
    cloud.holder = racer;
    cloud.wait = cloudFirstWait;
    cloud.born = clock;
    thunder.push_back(cloud);
}

bool RaceItems::hasCloud(unsigned racer) const {
    return std::ranges::any_of(thunder, [&](const Cloud& cloud) { return cloud.holder == racer; });
}

// The racers a cloud past its first 30 updates leaves and that no cloud ever moves to.
bool RaceItems::cloudBlocked(unsigned racer, unsigned cloudless) const {
    const auto& status = statuses[racer];
    return status.star || status.mega || status.bullet || (cloudless >> racer & 1);
}

// The kart update's bumps (0x80570DA8 to 0x8079A578): each cloud over the kart that bumped moves to
// the kart it bumped when it may (0x807B0B4C, 0x807B1108). A cloud that just moved waits 45
// updates, so no cloud moves twice in one update.
void RaceItems::passClouds(std::span<const KartContact> contacts, unsigned cloudless) {
    for (const auto& [source, receiver] : contacts) {
        if (source >= racerCount || receiver >= racerCount || source == receiver) continue;
        if (!retro && teams && (*teams)[source] == (*teams)[receiver]) continue;
        if (cloudBlocked(receiver, cloudless)) continue;
        for (auto& cloud : thunder) {
            if (cloud.holder != source || cloud.wait > 0 || cloud.elapsed >= cloudPassLimit ||
                cloud.passes >= cloudMaxPasses)
                continue;
            cloud.passer = int(source);
            cloud.holder = receiver;
            ++cloud.passes;
            cloud.wait = cloudPassWait;
            cloud.elapsed = std::min(cloud.elapsed, cloudPassElapsed);
            log.push_back({clock, ItemObject::cloud, source, receiver, -1, ItemHit::Event::cloudPass});
        }
    }
}

// The cloud object update (0x807AF76C), after the item holders: a cloud awarded this update first
// counts on the next. One past 30 updates old vanishes from a cloudless holder. Otherwise it
// strikes when elapsed reaches 600.
void RaceItems::updateClouds(unsigned cloudless) {
    for (std::size_t i = 0; i < thunder.size();) {
        auto& cloud = thunder[i];
        bool gone = false;
        if (cloud.born != clock) {
            gone = ++cloud.age > cloudGuardAge && cloudBlocked(cloud.holder, cloudless);
            if (!gone) {
                --cloud.wait;
                gone = ++cloud.elapsed >= cloudFrames;
                if (gone) strike(cloud);
            }
        }
        if (gone)
            thunder.erase(thunder.begin() + std::ptrdiff_t(i));
        else
            ++i;
    }
}

// 0x805805EC: shrink and the cloud's action through 0x80580778, or Retro Rewind's Mega (0x803D1888).
void RaceItems::strike(const Cloud& cloud) {
    const unsigned holder = cloud.holder;
    auto& status = statuses[holder];
    ItemHit hit{clock, ItemObject::cloud, cloud.passer >= 0 ? unsigned(cloud.passer) : holder, holder, -1,
                ItemHit::Event::cloudStrike};
    if (megaCloud) {
        // As a used mega mushroom (PlayerSub10_activateMega).
        status.mega = megaFrames;
        status.shrink = 0;
    } else {
        status.shrink = std::max(status.shrink, cloudShrink);
        if (status.action.start(action::cloudStrike, 1, {}, false, gate)) hit.action = action::cloudStrike;
        hitHolder(holder);
    }
    log.push_back(hit);
}

// ---------------------------------------------------------------- status

void KartStatus::age(float megaLimit) {
    if (bulletEnds) bullet = bulletEnds = false;
    if (mega) {
        --mega;
        megaScale = std::min(megaLimit, megaScale + megaGrow);
    } else {
        megaScale = std::max(1.f, megaScale - megaShrink);
    }
    if (star) --star;
    if (shrink) {
        --shrink;
        shrinkFactor = std::max(shrinkFloor, shrinkFactor - shrinkDown);
    } else {
        shrinkFactor = std::min(1.f, shrinkFactor + shrinkUp);
    }
}

// The kart updates of this tick ran before the item step: their countdown comes first.
void RaceItems::ageStatus() {
    for (unsigned i = 0; i < racerCount; ++i) statuses[i].age(karts[i].megaScale);
}

// Status timers and the drive each racer takes into its next update.
void RaceItems::updateStatus(const RaceFrame& previous, unsigned active, unsigned cloudless) {
    updateClouds(cloudless);
    for (unsigned i = 0; i < racerCount; ++i) {
        auto& status = statuses[i];
        auto& holder = holders[i];
        kartScales(i, previous.racers[i].entry.vehicleId);
        if (status.ink) --status.ink;
        // The next kart update counts down before it drives, so it sees a Star of 1 as ended.
        KartStatus next = status;
        next.age(karts[i].megaScale);
        // The inventory a hit shakes loose (0x807BC6E8).
        if (holder.dropTimer) {
            --holder.dropTimer;
            if ((holder.dropTimer == 7 || holder.dropTimer == 5 || holder.dropTimer == 3) && holder.inventory.count &&
                --holder.inventory.count == 0)
                holder.inventory = {};
        }
        auto& drive = drives[i];
        drive = {};
        drive.topFactor = next.shrinkFactor;
        // The kart's next update moves with the press that the next step's updatePresses shows.
        next.press.advance(recovery);
        drive.pressY = next.press.y;
        drive.travelScale = std::max(next.press.y, karts[i].shrinkScale);
        drive.star = next.star > 0;
        drive.mega = next.mega > 0;
        drive.cloud = hasCloud(i);
        drive.action = (active >> i & 1) ? status.action.update(previous.racers[i].grounded) : ActionStep{};
        if (status.bullet) {
            // The next kart update runs the ride first; the update it ends on drives without it.
            const auto& racer = previous.racers[i];
            const std::uint8_t lap = paths ? paths->lap(racer.standing) : 0;
            if (holder.bullet.update(itemRoute(), origin(racer.pose), lap, racer.place, racer.state.cannon >= 0)) {
                drive.bullet = true;
                const unsigned target = holder.bullet.target();
                drive.bulletTarget = target < itemPoints.size() ? itemPoints[target].position
                                                                : origin(racer.pose) + flat(column(racer.pose, 2)) * 1000;
            } else {
                status.bulletEnds = true;
            }
        }
        drive.ignoreSurface = drive.star || drive.bullet || drive.cloud;
        drive.surfaceProof = drive.mega || drive.bullet || drive.cloud;
    }
}

}  // namespace native::race
