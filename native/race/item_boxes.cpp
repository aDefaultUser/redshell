#include "item_boxes.hpp"

#include <algorithm>
#include <bit>
#include <limits>
#include <stdexcept>

#include "physics_math.hpp"
#include "table_trig.hpp"

namespace native::race {
namespace {

constexpr float routeLift = 180;  // 0x809C4324, also the 180 of 0x808A3D9C, 0x808A3DB0 and 0x808A44B0
constexpr float tension = .1f;     // rail data +0x20 (0x808A0AF4)
constexpr std::uint16_t box = 101, ground = 118, path = 201, launched = 212, line = 213, wave = 238;

std::int16_t signedSetting(const CourseObject& object, unsigned i) { return std::bit_cast<std::int16_t>(object.settings[i]); }

// The order of every vector length in these routines (EGG::Vector3f::normalise and friends).
float squared(Vec3 v) { return v.z * v.z + (v.x * v.x + v.y * v.y); }
float root(Vec3 v) { return course::math::root(squared(v)); }
// EGG::Vector3f::normalise2 (0x80243B6C).
Vec3 normalise(Vec3 v) {
    const float s = squared(v);
    return s > std::numeric_limits<float>::epsilon() ? v * course::math::inverseRoot(s) : v;
}
// EGG::Math sin of radians: the table sine at 128 / pi indices per radian (0x8022F860).
float sine(float degrees) { return course::trig::sinIndex(degrees * .0174532924f * course::trig::indexPerRadian); }

// ObjFlow.bin rows are 0x74 bytes: the identifier, then the sphere shape 1 at +0x6a and its radius at +0x6c.
std::optional<float> flowRadius(std::span<const std::uint8_t> flow, std::uint16_t id) {
    const auto word = [&](std::size_t at) { return std::uint16_t(flow[at] << 8 | flow[at + 1]); };
    const std::size_t count = flow.size() >= 2 ? word(0) : 0;
    if (flow.size() < 2 + 0x74 * count) throw std::runtime_error("Truncated ObjFlow.bin");
    for (std::size_t i = 0; i < count; ++i) {
        const auto row = 2 + 0x74 * i;
        if (word(row) == id && word(row + 0x6a) == 1) return float(word(row + 0x6c));
    }
    return std::nullopt;
}

// 0x8076C85C and 0x8076D044: the signed seventh setting counts the boxes, zero selecting five.
std::size_t launchedBoxes(const CourseObject& object) {
    const int count = signedSetting(object, 6);
    return count == 0 ? 5 : std::size_t(std::max(count, 0));
}

// A segment of zero length is passed at once by any motion (the original divides by zero).
float perLength(float distance, float size) { return size > 0 ? distance / size : distance > 0 ? 2.f : 0.f; }

}  // namespace

ItemBox ItemBox::place(const CourseObject& object, float flowRadius) {
    ItemBox box;
    box.center = object.position + Vec3{0, 180 + float(signedSetting(object, 6)), 0};
    box.radius = flowRadius * .9f;
    const unsigned variant = object.settings[5];
    box.delay = variant == 4 || variant == 5 ? 600 : variant == 6 ? 900 : 150;
    box.fast = variant >= 2 && variant <= 4;
    box.humanRow = object.settings[1];
    box.cpuRow = object.settings[2];
    box.id = object.id;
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

void ItemBox::hit() {
    active = false, counter = 0;
    // 0x8076CEFC stops a 212 box, 0x8076E0BC keeps a 213 box moving hidden.
    if (carried != Carried::no) solid = false, carried = travels ? Carried::hidden : Carried::stopped;
}

ItemBoxView ItemBox::view() const {
    ItemBoxView view;
    view.center = center;
    view.jumped = jumped;
    view.visible = carried != Carried::no ? drawn : active ? counter >= 1 : counter == 0;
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

BoxRail::BoxRail(const ObjectRoute& route, float speedSetting)
    : smooth(route.smooth), bounce(!route.cyclic), base(speedSetting), speed(speedSetting) {
    for (const auto& p : route.points) points.push_back(p);
    if (points.size() < 2) throw std::invalid_argument("item box route needs two points");
    const int n = count(), segments = bounce ? n - 1 : n;
    if (!smooth) {
        // 0x806EF9B4: straight lengths, the closing one too on a loop.
        for (int i = 0; i < segments; ++i) {
            const float s = squared(pointAt(i + 1) - pointAt(i));
            total = total + (s > std::numeric_limits<float>::epsilon() ? course::math::root(s) : 0.f);
        }
    } else {
        // 0x806EDA04: handles toward the neighbours' chord, quarter handles at open ends.
        const auto toward = [](Vec3 from, Vec3 at, Vec3 to) {
            const Vec3 d = to - from;
            const float size = root(d);
            return at + normalise(d) * (size * tension);
        };
        for (int k = 0; k < segments; ++k) {
            Curve c;
            c.p0 = pointAt(k), c.p1 = pointAt(k + 1);
            c.c1 = bounce && k == 0 ? (c.p1 - c.p0) * .25f + c.p0 : toward(pointAt(k - 1), c.p0, c.p1);
            c.c2 = bounce && k == segments - 1 ? (c.p0 - c.p1) * .25f + c.p1 : toward(pointAt(k + 2), c.p1, c.p0);
            curves.push_back(c);
        }
        // 0x806EE56C: ten chords per curve and their normalized starts.
        for (auto& c : curves) {
            std::array<Vec3, 11> sample{};
            for (unsigned i = 0; i < sample.size(); ++i) {
                const float s = .1f * float(i), u = 1 - s, s2 = s * s, a = 3 * s;
                sample[i] = ((c.p0 * ((u * u) * u) + c.c1 * (a * (u * u))) + c.c2 * ((3 * s2) * u)) + c.p1 * (s2 * s);
            }
            float sum = 0;
            for (unsigned i = 0; i < c.table.size(); ++i) {
                c.table[i] = sum;
                sum = sum + root(sample[i] - sample[i + 1]);
            }
            if (sum > 0)
                for (float& v : c.table) v = v / sum;
            c.length = sum;
            c.inverse = sum > 0 ? 1.f / sum : 0.f;
            total = total + sum;
        }
    }
    start(0, 0);
}

Vec3 BoxRail::pointAt(int i) const {
    const int n = count();
    i = bounce ? std::clamp(i, 0, n - 1) : (i % n + n) % n;
    return points[unsigned(i)].position;
}

float BoxRail::setting(int i) const { return i >= 0 && i < count() ? float(points[unsigned(i)].setting1) : 0.f; }

const BoxRail::Curve& BoxRail::curve(int i) const { return curves[unsigned(std::clamp(i, 0, int(curves.size()) - 1))]; }

float BoxRail::spanLength() const { return root(span); }

bool BoxRail::atEnd() const {
    return bounce ? (forward && next == count()) || (!forward && next == -1) : next == count();
}

// 0x806ED34C: the speeds at both ends of the segment, zero meaning the route speed.
void BoxRail::reload() {
    from = setting(cur), to = setting(next);
    if (from == 0) from = base;
    if (to == 0) to = base;
}

void BoxRail::moveIndices() {
    const int d = forward ? 1 : -1;
    cur += d, next += d;
    if (!bounce) {
        if (next == count()) next = 0;
        if (cur == count()) cur = 0;
    }
}

float BoxRail::stepFor(float value) const {
    if (!smooth) return perLength(value, spanLength());
    const auto& c = curve(forward ? cur : next);
    return c.length > 0 ? value * c.inverse : perLength(value, 0);
}

void BoxRail::setSpeed(float value) {
    speed = value;
    step = stepFor(value);
}

void BoxRail::start(float t0, int point) {
    const int n = count();
    point = (point % n + n) % n;
    t = t0;
    cur = point;
    if (!smooth) {
        // A start on the last point heads back; a loop marks it forward.
        if (point == n - 1)
            next = point - 1, forward = !bounce;
        else
            next = point + 1, forward = true;
        span = pointAt(next) - pointAt(cur);
        speed = from = to = base;
        step = stepFor(base);
    } else {
        // The step comes from the speed of the previous run before the reset.
        if (point == n - 1 && bounce)
            next = point - 1, forward = false;
        else
            next = point + 1 == n ? 0 : point + 1, forward = true;
        step = stepFor(speed);
        speed = from = to = base;
    }
    at = pointAt(cur);
    easing = false;
}

// 0x806F0610.
void BoxRail::stepLinear() {
    const float distance = (t - 1) * spanLength();
    moveIndices();
    span = pointAt(next) - pointAt(cur);
    t = perLength(distance, spanLength());
    if (atEnd()) t = 0;
    if (t > 1) t = .99f;
    if (easing) reload();
}

// 0x806EF664.
void BoxRail::stepSmooth() {
    const float rest = t - 1;
    if (!bounce)
        t = rest * curve(cur).length * curve(next).inverse;
    else if (next == 0 || next == count() - 1)
        t = 0;
    else if (!forward)
        t = rest * curve(cur - 1).length * curve(next - 1).inverse;
    else
        t = rest * curve(cur).length * curve(next).inverse;
    if (t > 1) t = .99f;
    moveIndices();
    if (easing) reload();
}

BoxRail::Signal BoxRail::finish(Signal signal) {
    if (atEnd()) {
        signal = Signal::ended;
        if (bounce) {
            if (forward)
                forward = false, next -= 2;
            else
                forward = true, next += 2;
        }
    }
    if (!smooth) span = pointAt(next) - pointAt(cur);
    step = stepFor(speed);
    return signal;
}

// 0x806EF0F8: the curve parameter at a share of its length, from the sampled lengths.
float BoxRail::arcParameter(float u, const Curve& c) const {
    unsigned k = 0;
    float fraction = 0;
    for (unsigned j = 0; j + 1 < c.table.size(); ++j)
        if (c.table[j] <= u && u < c.table[j + 1]) fraction = (u - c.table[j]) / (c.table[j + 1] - c.table[j]), k = j;
    const float last = c.table.back();
    if (last <= u && u <= 1) k = unsigned(c.table.size() - 1), fraction = (u - last) / (1 - last);
    return .1f * float(k) + .1f * fraction;
}

BoxRail::Signal BoxRail::advance() {
    // 0x806ED3E4: the speed eases between the two points' speeds along the segment.
    if (easing) setSpeed((1 - t) * from + t * to);
    if (!smooth) {
        t = t + step;
        at = pointAt(cur) * (1 - t) + pointAt(next) * t;
        if (!(t > 1)) return Signal::moved;
        stepLinear();
    } else {
        // The position is taken before the parameter moves on (0x806EF224, 0x806EF350).
        const auto& c = curve(forward ? cur : next);
        const float s = arcParameter(forward ? t : 1 - t, c), u = 1 - s, s2 = s * s, a = 3 * s;
        at = ((c.p0 * ((u * u) * u) + c.c1 * (a * (u * u))) + c.c2 * ((3 * s2) * u)) + c.p1 * (s2 * s);
        t = t + step;
        if (!(t > 1)) return Signal::moved;
        stepSmooth();
    }
    return finish(Signal::passed);
}

bool isItemBox(std::uint16_t id) {
    return id == box || id == ground || id == path || id == launched || id == line || id == wave;
}

std::vector<BoxSlot> itemBoxSlots(const CourseRoute& route) {
    std::vector<BoxSlot> slots;
    for (std::size_t row = 0; row < route.objects.size(); ++row) {
        const auto& object = route.objects[row];
        if (!(object.presence & 1) || !isItemBox(object.id)) continue;
        const std::size_t boxes = object.id == launched || object.id == line ? launchedBoxes(object) : 1;
        for (std::size_t child = 0; child < boxes; ++child) slots.push_back({row, object.id, unsigned(child)});
    }
    return slots;
}

ItemBoxes::ItemBoxes(const CourseRoute& route, std::span<const std::uint8_t> objFlow) {
    const auto slots = itemBoxSlots(route);
    std::optional<float> boxRadius;
    const auto radius = [&](std::uint16_t id) {
        // 213 boxes report the plain box (0x8076E9E4). A missing row falls back to it.
        if (id != line)
            if (const auto own = flowRadius(objFlow, id)) return *own;
        if (!boxRadius) boxRadius = flowRadius(objFlow, box);
        if (!boxRadius) throw std::runtime_error("ObjFlow.bin has no item box sphere");
        return *boxRadius;
    };
    for (std::size_t i = 0; i < slots.size(); ++i) {
        const auto& slot = slots[i];
        const auto& object = route.objects[slot.row];
        auto placed = ItemBox::place(object, radius(slot.id));
        placed.row = slot.row;
        Motion motion;
        // ObjItemBox_construct leaves every box returned with counter 0. The stationary box keeps
        // its settled start, as the player has always drawn it.
        if (slot.id != box) placed.counter = 0;
        const bool routed = object.route < route.objectRoutes.size() && route.objectRoutes[object.route].points.size() >= 2;
        // 0x80820980: the route speed is the signed first setting.
        if (routed && slot.id != box && slot.id != ground)
            motion.rail.emplace(route.objectRoutes[object.route], float(signedSetting(object, 0)));
        switch (slot.id) {
            case ground:
                motion.kind = Kind::ground;
                motion.dropRadius = radius(ground);
                motion.lift = signedSetting(object, 6);
                break;
            case path:
                // 0x80828F98: start at the fifth setting, with that point's speed.
                motion.kind = Kind::path;
                if (motion.rail) {
                    motion.rail->start(0, signedSetting(object, 4));
                    if (const auto s = motion.rail->point().setting1) motion.rail->setSpeed(float(s));
                    placed.center = motion.rail->position() + Vec3{0, routeLift, 0};
                }
                break;
            case launched:
            case line:
                motion.kind = slot.id == line ? Kind::line : Kind::launched;
                placed.carried = ItemBox::Carried::stopped;
                placed.travels = slot.id == line;
                if (slot.child == 0) {
                    // 0x8076CAC4, 0x8076D604: the first launch after the fifth setting, else the sixth.
                    const auto first = signedSetting(object, 4);
                    launchers.push_back({.first = i,
                                         .count = launchedBoxes(object),
                                         .timer = first ? first : signedSetting(object, 5),
                                         .repeat = signedSetting(object, 5),
                                         .cursor = 0,
                                         .line = slot.id == line});
                }
                break;
            case wave:
                // 0x8077CF44: a wait of the fifth setting, then a sine of half the route length
                // stepping 360 / first setting degrees from 90.
                motion.kind = Kind::wave;
                motion.wait = signedSetting(object, 4);
                if (motion.rail) {
                    motion.amplitude = motion.rail->length() * .5f;
                    const auto period = signedSetting(object, 0);
                    // A zero period divides by zero in the original. It is held still here.
                    motion.phaseStep = period ? 360.f / float(period) : 0.f;
                    motion.phase = 90;
                    motion.offset = motion.amplitude * sine(90);
                }
                break;
            default: break;
        }
        all.push_back(placed);
        motions.push_back(std::move(motion));
    }
}

void ItemBoxes::settle(const GroundProbe& probe, bool pinHorizontal) {
    pinned = pinHorizontal;
    if (!probe) return;
    for (std::size_t i = 0; i < all.size(); ++i) {
        auto& m = motions[i];
        if (m.kind != Kind::ground) continue;
        Vec3 at = all[i].center;
        while (at.y > 0) {
            if (const auto landing = probe(at, m.dropRadius)) {
                at = (at - landing->push + Vec3{0, routeLift, 0}) + Vec3{0, float(m.lift), 0};
                m.landed = at;
                m.carry = landing->carry;
                break;
            }
            at = at - Vec3{0, 50, 0};
        }
        all[i].center = at;
    }
}

void ItemBoxes::move(ItemBox& b, Motion& m) {
    auto& rail = m.rail;
    const auto place = [&] {
        b.center = rail->position() + Vec3{0, routeLift, 0};
        b.jumped = m.restarted;
        m.restarted = false;
    };
    switch (m.kind) {
        case Kind::fixed: return;
        case Kind::ground:
            if (!m.carry) return;
            b.center = m.carry(m.landed);
            if (pinned) b.center.x = m.landed.x, b.center.z = m.landed.z;
            return;
        case Kind::path:
            // 0x80829074: a point with second setting 1 takes the box without a racer and
            // restarts the route. Each update then applies the current point's speed.
            if (!rail) return;
            if (rail->point().setting2 == 1) {
                if (b.active) b.hit();
                rail->start(0, 0);
                m.restarted = true;
            } else {
                rail->advance();
            }
            if (const auto s = rail->point().setting1) rail->setSpeed(float(s));
            place();
            return;
        case Kind::launched:
            // 0x8076CDB8: shown and solid while moving, stopped by the route's end.
            b.drawn = b.solid = b.carried == ItemBox::Carried::shown;
            if (b.carried != ItemBox::Carried::shown || !rail) return;
            if (rail->advance() == BoxRail::Signal::ended) b.carried = ItemBox::Carried::stopped;
            place();
            return;
        case Kind::line:
            // 0x8076DAF4: a hidden box rides inside its block until a point with second setting
            // 2 shows it. Setting 1 closes the press (not drawn here).
            b.drawn = b.solid = b.carried == ItemBox::Carried::shown;
            if (b.carried == ItemBox::Carried::stopped || !rail) return;
            switch (rail->advance()) {
                case BoxRail::Signal::passed:
                    if (rail->point().setting2 == 2) b.carried = ItemBox::Carried::shown, b.active = true;
                    break;
                case BoxRail::Signal::ended: b.carried = ItemBox::Carried::stopped; break;
                case BoxRail::Signal::moved: break;
            }
            place();
            return;
        case Kind::wave:
            // 0x8077D024: the route advances by the change of the sine offset.
            if (!m.waving) {
                // The first move leaves the marker for the route.
                if (--m.wait < 0) m.waving = m.restarted = true;
                return;
            }
            if (!rail) return;
            {
                m.phase = m.phase + m.phaseStep;
                const float previous = m.offset;
                m.offset = m.amplitude * sine(m.phase);
                float change = m.offset - previous;
                if (change <= 0) change = -change;
                rail->setSpeed(change);
                if (rail->advance() == BoxRail::Signal::ended) {
                    m.phase = 90;
                    m.offset = m.amplitude * sine(90);
                }
            }
            place();
            return;
    }
}

// 0x8076CBF8 and 0x8076D828: the box returns to the route start and eases its speeds. A 212
// box shows from its next update; a 213 box starts hidden inside its block.
void ItemBoxes::launch(ItemBox& b, Motion& m, bool lineBox) {
    if (!m.rail) return;
    if (lineBox) {
        b.carried = ItemBox::Carried::hidden;
    } else {
        b.carried = ItemBox::Carried::shown;
        b.active = true;
    }
    m.rail->start(0, 0);
    m.rail->easeSpeeds();
    m.restarted = true;
}

void ItemBoxes::update() {
    for (std::size_t i = 0; i < all.size(); ++i) {
        all[i].jumped = false;
        all[i].update();
        move(all[i], motions[i]);
    }
    // 0x8076CB08 and 0x8076D64C: launch the next box in turn, then wait the sixth setting.
    for (auto& l : launchers) {
        if (--l.timer >= 1) continue;
        l.timer = l.repeat;
        if (!l.count) continue;
        launch(all[l.first + l.cursor], motions[l.first + l.cursor], l.line);
        if (++l.cursor == l.count) l.cursor = 0;
    }
}

}  // namespace native::race
