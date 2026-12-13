// Item box, roulette and inventory checks. Without arguments only the self-contained cases run.
// check_items [--geometry FILE HITS CANDIDATES]... [--decide FILE]... [--roulette FILE]...
//             [--course COMMON.szs [MOD_ASSETS.szs|-] COURSE.szs BOXES]...
//             [--tables COMMON.szs [MOD_ASSETS.szs|-]]...
// --geometry replays a recorded geometry.txt contact trace of item box shape poses, and
// --decide and --roulette replay recorded {pal,retro}-{decide,roulette}.tsv item rows. --course
// loads the item tables and boxes of a course from the supplied archives, and --tables checks the
// item tables of each item mode and the draws and roulettes they give.
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <initializer_list>
#include <optional>
#include <sstream>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "archive.hpp"
#include "course_physics.hpp"
#include "cpu_items.hpp"
#include "race_frame.hpp"
#include "race_items.hpp"
#include "rank_manager.hpp"

using namespace native::race;

namespace {

int failures = 0;
void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        std::printf("FAIL %s\n", what.c_str());
    }
}

// The trace prints big-endian float words in host byte order.
float word(const std::string& text) {
    const auto v = std::uint32_t(std::stoul(text, nullptr, 16));
    return std::bit_cast<float>(v >> 24 | (v >> 8 & 0xff00) | (v << 8 & 0xff0000) | v << 24);
}
std::vector<float> array(const std::string& line) {
    std::vector<float> values;
    const auto open = line.find('{');
    std::stringstream in(line.substr(open + 1, line.find('}') - open - 1));
    for (std::string item; std::getline(in, item, ',');) values.push_back(word(item));
    return values;
}

void geometry(const char* path, unsigned expectedHits, unsigned expectedCandidates) {
    std::ifstream in(path);
    check(bool(in), std::string("open ") + path);
    std::vector<std::string> lines;
    for (std::string line; std::getline(in, line);) lines.push_back(line);
    unsigned candidates = 0, hits = 0, agree = 0;
    float worst = 0, closestHit = -1e9f, closestMiss = 1e9f;
    for (std::size_t i = 0; i + 4 < lines.size(); ++i) {
        if (!lines[i].starts_with("check ")) continue;
        std::stringstream row(lines[i]);
        std::vector<std::string> f;
        for (std::string w; row >> w;) f.push_back(w);
        const unsigned count = unsigned(std::stoul(f[5]));
        const float kartRadius = word(f[6]), boxRadius = word(f[7]);
        const Vec3 center{word(f[8]), word(f[9]), word(f[10])};
        const auto world = array(lines[i + 1]), local = array(lines[i + 2]);
        std::stringstream racer(lines[i + 3]);
        std::string tag, player, scaleWord;
        racer >> tag >> player >> scaleWord;
        const float scale = word(scaleWord);
        const auto values = array(lines[i + 4]);
        native::course::Transform3 pose{};
        std::copy_n(values.begin(), 12, pose.begin());
        const bool hit = i + 5 < lines.size() && lines[i + 5].starts_with("hit ");
        ++candidates;
        hits += hit;
        // The local points are a vehicle hull. The kart scale applies to them before the pose.
        int vehicle = -1;
        for (unsigned v = 0; v < 37 && vehicle < 0; ++v) {
            const auto points = hullPoints(v);
            bool same = points.size() == count;
            for (unsigned p = 0; same && p < count; ++p)
                same = points[p].x == local[3 * p] && points[p].y == local[3 * p + 1] && points[p].z == local[3 * p + 2];
            if (same) vehicle = int(v);
        }
        check(vehicle >= 0, "hull at " + lines[i]);
        check(kartRadius == 70 * scale && boxRadius == 215 * .9f, "radii at " + lines[i]);
        for (unsigned p = 0; p < count; ++p) {
            const float x = local[3 * p] * scale, y = local[3 * p + 1] * scale, z = local[3 * p + 2] * scale;
            for (unsigned r = 0; r < 3; ++r) {
                const float w = pose[4 * r] * x + pose[4 * r + 1] * y + pose[4 * r + 2] * z + pose[4 * r + 3];
                worst = std::max(worst, std::abs(w - world[3 * p + r]));
            }
        }
        if (vehicle < 0) continue;
        const float gap = hullGap(pose, unsigned(vehicle), scale, center, boxRadius);
        agree += (gap < 0) == hit;
        if (hit) closestHit = std::max(closestHit, gap);
        else closestMiss = std::min(closestMiss, gap);
    }
    std::printf("%s: %u candidates, %u hits, %u decisions agree, world error %.4f, closest hit %.3f, closest miss %.3f\n",
                path, candidates, hits, agree, worst, closestHit, closestMiss);
    check(candidates == expectedCandidates && hits == expectedHits, "candidate and hit counts");
    check(agree == candidates, "contact decisions");
    check(worst <= .004f, "world vertices");
}

void decide(const char* path) {
    std::ifstream in(path);
    check(bool(in), std::string("open ") + path);
    unsigned rows = 0, agree = 0;
    for (std::string line; std::getline(in, line);) {
        if (line.empty() || line[0] == '#') continue;
        std::stringstream row(line);
        unsigned long long tick, high, low, count;
        row >> tick >> high >> low >> count;
        std::array<std::uint16_t, itemKinds> weights{};
        for (unsigned i = 0; i < count; ++i) row >> weights[i];
        unsigned item;
        row >> item;
        cpu::Random random{high << 32 | low};
        ++rows;
        agree += unsigned(drawItem(weights, random)) == item;
    }
    std::printf("%s: %u of %u draws agree\n", path, agree, rows);
    check(rows && agree == rows, "item draws");
}

// Updates until the award, with the shown icon never the decided one before the stop.
unsigned award(unsigned stopPress, bool fast = false, bool decidedShown = false) {
    Roulette r;
    r.start(Item::mushroom, Item::banana, fast);
    for (unsigned update = 1; update < 400; ++update)
        if (r.update(update == stopPress, [&](Item) { return decidedShown ? Item::mushroom : Item::banana; }))
            return update;
    return 0;
}

void roulette(const char* path) {
    std::ifstream in(path);
    check(bool(in), std::string("open ") + path);
    unsigned rows = 0, agree = 0;
    for (std::string line; std::getline(in, line);) {
        if (line.empty() || line[0] == '#') continue;
        std::stringstream row(line);
        unsigned start, kart, fast, stop, set;
        row >> start >> kart >> fast >> stop >> set;
        ++rows;
        // The award is the first crossing after the stop when the decided item already showed.
        agree += set == award(stop, fast) || set == award(stop, fast, true);
    }
    std::printf("%s: %u of %u roulette awards agree\n", path, agree, rows);
    check(rows && agree == rows, "roulette awards");
}

void course(const char* common, const char* assets, const char* track, unsigned expected) {
    auto shared = native::loadArchive(common);
    const bool retro = std::string_view(assets) != "-";
    if (retro)
        for (auto& [name, bytes] : native::loadArchive(assets)) shared.insert_or_assign(name, std::move(bytes));
    const auto members = native::loadArchive(track);
    const auto flow = members.contains("ObjFlow.bin") ? members.at("ObjFlow.bin") : shared.at("ObjFlow.bin");
    const auto route = readRoute(members.at("course.kmp"));
    RaceItems items(route, shared.at(retro ? "ItemSlotRR.bin" : "ItemSlot.bin"), flow, retro);
    bool radius = true;
    for (const auto& box : items.boxes()) radius = radius && box.radius == 215 * .9f && box.delay == 150;
    std::printf("%s: %zu item boxes\n", track, items.boxes().size());
    check(items.boxes().size() == expected && radius, std::string("course boxes ") + track);
}

void lifecycle() {
    // Measured return of a hit box to the course, in updates after the contact.
    ItemBox box;
    box.hit();
    for (unsigned t = 0; t <= 170; ++t) {
        if (t) box.update();
        const auto view = box.view();
        const bool visible = t == 0 || t >= 152, collides = t >= 161;
        check(view.visible == visible && box.collidable() == collides, "box state at " + std::to_string(t));
        check(box.active == (t >= 151), "box active at " + std::to_string(t));
    }
    ItemBox growing;
    growing.hit();
    for (unsigned t = 0; t < 152 + 11; ++t) growing.update();
    check(growing.counter == 12 && growing.view().lift == 45, "return peak");
    for (unsigned t = 0; t < 6; ++t) growing.update();
    check(growing.counter == 18 && growing.view().lift == 0 && growing.view().scale == .9f * (.01f + 1.f),
          "last return update");
    growing.update();
    check(growing.view().scale == .9f && growing.view().lift == 0, "settled box");

    // Measured roulette timing for a box contact at 4171, with updates counted from 1.
    check(award(0) == 214, "default award at 4384");
    check(award(60) == 70, "press at 4230 awards at 4240");
    check(award(59) == 214, "press at 4229 fails");
    check(award(184) == 214, "press at 4354 still awards at 4384");
    check(award(60, true) == award(0, true), "fast boxes ignore the press");
}

std::vector<std::uint8_t> slotFile() {
    // Six tables of 12 places, the special one with 16 rows; only mushrooms by place.
    std::vector<std::uint8_t> file{6};
    for (unsigned t = 0; t < 6; ++t) {
        const unsigned places = t == 5 ? 16 : 12;
        file.push_back(std::uint8_t(places));
        file.push_back(itemKinds);
        for (unsigned item = 0; item < itemKinds; ++item)
            for (unsigned p = 0; p < places; ++p) file.push_back(item == unsigned(Item::mushroom) || t == 5 ? 10 : 0);
    }
    return file;
}

std::vector<std::uint8_t> flowFile() {
    std::vector<std::uint8_t> flow(2 + 0x74);
    flow[1] = 1;
    flow[3] = 101;
    flow[2 + 0x6b] = 1;
    flow[2 + 0x6c] = 0;
    flow[2 + 0x6d] = 215;
    return flow;
}

struct Race {
    CourseRoute route;
    std::vector<std::uint8_t> slot = slotFile(), flow = flowFile(), kartParam;
    RaceFrame frame;
    cpu::Random random{0x542d304d};
    RaceItems items;

    explicit Race(ItemRules rules = {}, bool retro = false, std::vector<std::uint8_t> karts = {})
        : route(makeRoute()), kartParam(std::move(karts)), items(route, slot, flow, retro, rules, kartParam) {
        for (unsigned i = 0; i < 12; ++i) {
            auto& racer = frame.racers[i];
            racer.entry.vehicleId = 1;
            racer.place = i + 1;
            racer.pose = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
            racer.pose[3] = 10000.f * float(i + 1);  // away from the box
        }
    }
    static CourseRoute makeRoute() {
        CourseRoute route;
        CourseObject box{};
        box.id = 101;
        box.presence = 1;
        route.objects.push_back(box);
        return route;
    }
    void park(unsigned racer) { frame.racers[racer].pose[3] = 0, frame.racers[racer].pose[7] = 100; }
    unsigned active = 0xfff;
    unsigned step(bool press, bool racing = true) { return items.step(frame, active, press ? 1 : 0, random, racing); }
    unsigned buttons(unsigned held) { return items.step(frame, active, held, random, true); }
    // The button held by one racer, with its stick at stickY.
    unsigned aim(unsigned racer, bool button, float stickY) {
        std::array<ItemControl, 12> controls{};
        controls[racer] = {button, stickY};
        return items.step(frame, active, controls, random, true);
    }
};

void inventory() {
    Race race;
    race.park(0);
    // A press held through GO is not fresh, and the first racing update already picks up. The
    // parked kart takes each return of the box, 161 updates after the previous contact, even
    // with a spinning roulette or a full inventory. Updates count from the contact as 0.
    race.step(true, false);
    race.step(true);
    check(!race.items.boxes()[0].active && race.items.roulette(0).spinning, "pickup at GO");
    const auto& box = race.items.boxes()[0];
    std::vector<unsigned> contacts;
    unsigned awarded = 0;
    for (unsigned t = 1; t <= 330; ++t) {
        const bool spinning = race.items.roulette(0).spinning;
        race.step(false);
        if (!box.active && box.counter == 0) contacts.push_back(t);
        if (spinning && !race.items.roulette(0).spinning) awarded = t;
    }
    check(contacts == std::vector<unsigned>{161, 322}, "box contacts");
    check(awarded && awarded < 214, "award at " + std::to_string(awarded));
    check(!race.items.roulette(0).spinning && race.items.held(0).item == Item::mushroom &&
              race.items.held(0).count == 1,
          "one mushroom after three contacts");
    check(race.step(true) == 1 && race.items.held(0).item == Item::none, "mushroom use");
    check(race.step(true) == 0, "holding does not use again");

    // CPUs draw from their own place and keep what they draw.
    Race field;
    field.park(5);
    field.step(false);
    for (unsigned i = 0; i < 300; ++i) check(field.step(i % 2 == 0) == 0, "CPUs do not use");
    check(field.items.held(5).item == Item::mushroom && field.items.held(0).item == Item::none, "CPU inventory");

    // Three mushrooms for solo fixtures, used on separate fresh presses from GO.
    Race solo({.tripleMushrooms = 1});
    check(solo.step(true, false) == 0 && solo.items.held(0).count == 3, "no use before GO");
    check(solo.step(true) == 0, "held through GO");
    solo.step(false);
    check(solo.step(true) == 1 && solo.items.held(0).count == 2, "first mushroom");
    solo.step(false);
    check(solo.step(true) == 1 && solo.items.held(0).count == 1, "second mushroom");
    solo.step(false);
    check(solo.step(true) == 1 && solo.items.held(0).item == Item::none, "third mushroom");

    // The same inputs give the same draws and timing.
    Race a, b;
    a.park(0), b.park(0);
    for (unsigned i = 0; i < 500; ++i) a.step(i % 37 == 0), b.step(i % 37 == 0);
    const auto x = a.items.view(), y = b.items.view();
    check(x.racers[0].item == y.racers[0].item && a.random.state == b.random.state, "deterministic");
}

void emptyWeights() {
    // No weight at all still takes one number from the stream and gives a mushroom.
    cpu::Random random{0x542d304d}, reference = random;
    std::array<std::uint16_t, itemKinds> none{};
    check(drawItem(none, random) == Item::mushroom, "empty weights draw a mushroom");
    reference.next();
    check(random.state == reference.state, "empty weights take one draw");
    std::array<std::uint16_t, itemKinds> last{};
    last[itemKinds - 1] = 1;
    check(drawItem(last, random) == Item::tripleBanana, "single weight on the last item");

    // A table whose rows are all zero still starts a roulette and awards a mushroom.
    Race race;
    race.slot = slotFile();
    for (std::size_t at = 1; at < race.slot.size();) {
        const std::size_t size = std::size_t(race.slot[at]) * race.slot[at + 1];
        std::fill_n(race.slot.begin() + std::ptrdiff_t(at + 2), size, 0);
        at += 2 + size;
    }
    RaceItems empty(race.route, race.slot, race.flow, false);
    race.park(0);
    empty.step(race.frame, 1, 0, race.random, true);
    check(empty.roulette(0).spinning && empty.roulette(0).decided == Item::mushroom, "empty row roulette");
    for (unsigned i = 0; i < 300 && empty.roulette(0).spinning; ++i) empty.step(race.frame, 1, 0, race.random, true);
    check(empty.held(0).item == Item::mushroom, "empty row awards a mushroom");
}

// Each step reports the roulettes it updated, for the roulette sounds: every update from the
// pickup through the award, the award once with its item, nothing after a respawn cleared the
// roulette and nothing on a step before GO.
void rouletteTicks() {
    const auto spin = [](const RaceItems& items) { return items.view().roulettes[0]; };
    Race race;
    race.park(0);
    race.step(false, false);
    check(!spin(race.items).spun, "no roulette before GO");
    race.step(false);
    check(race.items.roulette(0).spinning && spin(race.items).spun, "the pickup update spins");
    unsigned updates = 1, awards = 0;
    for (unsigned t = 0; t < 400; ++t) {
        const bool spinning = race.items.roulette(0).spinning;
        race.step(false);
        const auto tick = spin(race.items);
        check(tick.spun == spinning, "roulette update at " + std::to_string(t));
        updates += tick.spun;
        if (tick.awarded != Item::none) {
            ++awards;
            check(tick.awarded == Item::mushroom && !race.items.roulette(0).spinning, "award update");
        }
        for (unsigned racer = 1; racer < 12; ++racer)
            check(!race.items.view().roulettes[racer].spun, "only the parked kart spins");
    }
    check(awards == 1 && updates > 60 && updates < 215, "one award after " + std::to_string(updates) + " updates");
    race.step(false, false);
    check(!spin(race.items).spun && spin(race.items).awarded == Item::none, "a held step reports nothing");

    Race cancelled;
    cancelled.park(0);
    cancelled.step(false);
    for (unsigned t = 0; t < 30; ++t) cancelled.step(false);
    cancelled.items.respawn(0);
    for (unsigned t = 0; t < 100; ++t) {
        cancelled.step(false);
        check(!spin(cancelled.items).spun && spin(cancelled.items).awarded == Item::none, "respawn ends the roulette");
    }

    // A thunder cloud award is reported as such, though nothing enters the inventory.
    Race cloud;
    cloud.slot = slotFile();
    for (std::size_t at = 1; at < cloud.slot.size();) {
        const unsigned places = cloud.slot[at], kinds = cloud.slot[at + 1];
        for (unsigned item = 0; item < kinds; ++item)
            for (unsigned p = 0; p < places; ++p)
                cloud.slot[at + 2 + item * places + p] = item == unsigned(Item::thunderCloud) ? 10 : 0;
        at += 2 + std::size_t(places) * kinds;
    }
    RaceItems clouds(cloud.route, cloud.slot, cloud.flow, false);
    cloud.park(0);
    Item awarded = Item::none;
    for (unsigned t = 0; t < 300 && awarded == Item::none; ++t) {
        clouds.step(cloud.frame, 1, 0, cloud.random, true);
        awarded = clouds.view().roulettes[0].awarded;
    }
    check(awarded == Item::thunderCloud && clouds.held(0).item == Item::none, "thunder cloud award");
}

void displayPool() {
    // CPUs draw from table 1 but show the human table 0 (0x807BB8D0): only bananas here.
    Race race;
    for (std::size_t at = 1, table = 0; at < race.slot.size(); ++table) {
        const unsigned places = race.slot[at], items = race.slot[at + 1];
        if (table == 0)
            for (unsigned item = 0; item < items; ++item)
                for (unsigned p = 0; p < places; ++p) race.slot[at + 2 + item * places + p] = item == unsigned(Item::banana) ? 10 : 0;
        at += 2 + std::size_t(places) * items;
    }
    for (const bool retro : {false, true}) {
        RaceItems items(race.route, race.slot, race.flow, retro);
        race.frame.racers[0].pose[3] = 10000;
        race.park(4);
        cpu::Random random{0x542d304d};
        bool onlyBananas = true;
        items.step(race.frame, 0xfff, 0, random, true);
        check(items.roulette(4).decided == Item::mushroom, "CPU draws from table 1");
        while (items.roulette(4).spinning) {
            onlyBananas = onlyBananas && items.roulette(4).shown == Item::banana;
            items.step(race.frame, 0xfff, 0, random, true);
            if (items.roulette(4).spinning && items.roulette(4).stopping) break;
        }
        check(onlyBananas, std::string("CPU roulette shows table 0") + (retro ? " in Retro" : ""));
    }
}

void activity() {
    // Inactive racers (in a cannon, falling, finished or an empty slot) neither take boxes nor
    // use items, but their item control edges still count.
    Race race({.tripleMushrooms = 1});
    race.park(0);
    race.active = 0;
    check(race.step(false) == 0 && race.items.boxes()[0].active, "inactive racer skips the box");
    check(race.step(true) == 0 && race.items.held(0).count == 3, "inactive racer keeps its item");
    race.active = 0xfff;
    check(race.step(true) == 0, "a press held from an inactive tick is not fresh");
    check(!race.items.boxes()[0].active, "active again takes the box");
    race.step(false);
    check(race.step(true) == 1 && race.items.held(0).count == 2, "fresh press after activity returns");

    // Time trial: no boxes, and a human and a ghost each with three mushrooms and their own control.
    Race trial({.boxes = false, .tripleMushrooms = 0b11});
    trial.park(0), trial.park(1);
    trial.buttons(0);
    check(trial.items.boxes()[0].active && !trial.items.view().boxes[0].visible, "time trial hides its boxes");
    check(trial.items.held(0).count == 3 && trial.items.held(1).count == 3 && trial.items.held(2).item == Item::none,
          "time trial inventories");
    check(trial.buttons(0b10) == 0b10 && trial.items.held(0).count == 3 && trial.items.held(1).count == 2,
          "ghost press uses only its own item");
    check(trial.buttons(0b11) == 0b01 && trial.items.held(0).count == 2 && trial.items.held(1).count == 2,
          "held ghost control does not repeat");
    const auto before = trial.random.state;
    for (unsigned i = 0; i < 200; ++i) trial.buttons(0);
    check(trial.random.state == before && !trial.items.roulette(0).spinning, "time trial draws nothing");
}

void press() {
    // Action 14 from a course object (0x80569978): 30 locked updates and a press of 30 + 240.
    // Y holds this update, then falls by 0.2 to 0.3, and without press_scale_up returns to 1 on
    // release. No item hit is recorded and the held item starts dropping.
    Race race({.held = [] {
        std::array<Item, 12> held{};
        held.fill(Item::none);
        held[1] = Item::banana;
        return held;
    }()});
    race.buttons(0);
    check(race.items.courseHit(1, action::crush14), "course hit starts action 14");
    check(race.items.hits().empty(), "course hit is not an item hit");
    check(race.items.status(1).press.remaining == 270, "action 14 presses for 270");
    std::vector<float> ys;
    unsigned locked = 0, clamped = 0, unlockedClamps = 0, pressed = 0, pressedFree = 0;
    for (unsigned e = 1; e <= 275; ++e) {
        race.buttons(0);
        ys.push_back(race.items.view().status[1].pressY);
        const auto& drive = race.items.drive(1);
        locked += drive.action.locked;
        clamped += drive.action.locked && drive.action.noRise;
        unlockedClamps += !drive.action.locked && drive.action.noRise;
        pressed += drive.pressY < 1;
        pressedFree += drive.pressY < 1 && !drive.action.noRise;
    }
    check(ys[0] == .8f && ys[1] == .6f && std::abs(ys[2] - .4f) < 1e-6f && ys[3] == .3f && ys[268] == .3f,
          "press falls to 0.3 and holds");
    check(ys[269] == 1 && race.items.status(1).press.remaining == 0, "press releases at 270");
    // The action flag stands for updates 0 to 30 and each one drives the next update.
    check(locked == 31, "action 14 locks 31 updates, got " + std::to_string(locked));
    // 0x80569A1C clamps the rising external velocity on exactly the action's updates; the rest of
    // the press keeps it.
    check(clamped == 31 && unlockedClamps == 0 && pressed == 268 && pressedFree == 237,
          "action 14 clamps " + std::to_string(clamped) + ", then " + std::to_string(pressedFree) + " of " +
              std::to_string(pressed) + " pressed updates do not");
    check(race.items.held(1).item == Item::none, "a crush drops the inventory");
    check(pressRecovery({}).empty(), "no driver.brres, no recovery curve");

    // A side swipe that replaces the crush keeps the press but none of the clamp.
    Race swiped;
    swiped.items.courseHit(1, action::crush14);
    for (unsigned e = 0; e < 5; ++e) swiped.buttons(0);
    const bool crushClamps = swiped.items.drive(1).action.noRise;
    check(crushClamps && swiped.items.courseHit(1, action::sideSwipe, 1, {1, 0, 0}), "swipe: replaces the crush");
    bool swipeClamps = false, pressHeld = true;
    for (unsigned e = 0; e < 40; ++e) {
        swiped.buttons(0);
        swipeClamps = swipeClamps || swiped.items.drive(1).action.noRise;
        pressHeld = pressHeld && swiped.items.drive(1).pressY < 1;
    }
    check(!swipeClamps && pressHeld, "swipe: no clamp while the crush's press holds");

    // A mega kart crushes the kart beside it with action 13: 20 + 480.
    Race mega({.held = [] {
        std::array<Item, 12> held{};
        held.fill(Item::none);
        held[0] = Item::megaMushroom;
        return held;
    }()});
    mega.park(0);
    mega.frame.racers[1].pose[3] = 100, mega.frame.racers[1].pose[7] = 100;
    mega.buttons(1);
    mega.buttons(0);
    check(!mega.items.hits().empty() && mega.items.hits().back().action == action::megaCrush &&
              mega.items.status(1).press.remaining == 500,
          "mega crush presses for 500");
    check(mega.items.hits().back().owner == 0 && mega.items.view().hits.size() == 1, "the crush is an item hit");
}

void trafficHits() {
    // Traffic hits come with the kart update and start in that update's step, once each press
    // has aged: detection tick T keeps Y at 1 with 270 to go, and Y falls from T + 1.
    Race race({.held = [] {
        std::array<Item, 12> held{};
        held.fill(Item::none);
        held[3] = Item::star;
        return held;
    }()});
    const auto tick = [&](std::vector<TrafficHit> hits) {
        KartTick karts;
        karts.traffic = hits;
        race.items.step(race.frame, race.active, 0u, race.random, true, {}, karts);
        return race.items.view().status[1].pressY;
    };
    const auto& status = race.items.status(1);
    const TrafficHit crush{1, action::crush14, 30}, swipe{1, 5, 25};
    race.buttons(1u << 3);
    check(race.items.status(3).star > 0, "traffic: racer 3 has a star");
    check(tick({crush}) == 1 && status.press.remaining == 270 && status.action.id() == action::crush14 &&
              race.items.drive(1).action.locked,
          "traffic crush: action and press 270 on the detection tick, Y still 1");
    check(race.items.hits().empty(), "traffic crush is not an item hit");
    // The same crush on the next update neither restarts the action nor the press.
    check(tick({crush}) == .8f && status.press.remaining == 269 && status.action.frame() == 2,
          "traffic crush: a repeat keeps the running action and press");
    check(tick({}) == .6f, "traffic crush: Y 0.6");
    // A swipe outranks the crush and replaces its action; the press keeps counting.
    const float y = tick({swipe});
    check(std::abs(y - .4f) < 1e-6f && status.action.id() == 5 && status.press.remaining == 267,
          "traffic swipe replaces the crush, press unchanged");
    check(tick({crush}) == .3f && status.action.id() == 5 && status.press.remaining == 266,
          "a crush under a swipe starts nothing");
    // Once the swipe ends, a new crush starts a fresh press after the old one aged this update.
    while (status.action.active()) tick({});
    const unsigned left = status.press.remaining;
    check(left > 0 && tick({crush}) == .3f && status.press.remaining == 270, "a later crush restarts the press");
    check(tick({}) == .8f, "the restarted press falls from the next update");
    // Respawning clears the press and the action.
    race.items.respawn(1);
    check(status.press.remaining == 0 && !status.action.active() && tick({}) == 1, "respawn clears the press");

    // Reactions without an action, inactive racers and star karts take nothing.
    check(tick({{1, -1, 29}}) == 1 && !status.action.active() && !status.press.active(), "a roof ride starts nothing");
    race.active &= ~(1u << 2);
    tick({{2, action::crush14, 30}});
    check(!race.items.status(2).action.active() && !race.items.status(2).press.active(), "inactive racer: no crush");
    race.active = 0xfff;
    tick({{3, action::crush14, 30}, {12, action::crush14, 30}});
    check(!race.items.status(3).action.active() && !race.items.status(3).press.active(), "a star kart takes no crush");
}

void trafficSwipes() {
    // A swipe's knock reaches the drive of its own step once, as 13 along it plus the hop of the
    // racer's vehicle in the frame: 40 for a kart (1), 45 for a bike (20).
    Race race({.held = [] {
        std::array<Item, 12> held{};
        held.fill(Item::none);
        held[3] = Item::star;
        return held;
    }()});
    race.buttons(1u << 3);
    race.frame.racers[2].entry.vehicleId = 20;
    const Vec3 knock{.6f, .28f, -.75f};
    const auto swipe = [&](unsigned racer) { return TrafficHit{racer, action::sideSwipe, 25, 0, {}, knock}; };
    const auto tick = [&](std::vector<TrafficHit> hits) {
        KartTick karts;
        karts.traffic = hits;
        race.items.step(race.frame, race.active, 0u, race.random, true, {}, karts);
    };
    const auto same = [](Vec3 a, Vec3 b) { return std::abs(a.x - b.x) + std::abs(a.y - b.y) + std::abs(a.z - b.z) < 1e-5f; };
    const auto push = [&](unsigned racer) { return race.items.drive(racer).action.push; };
    race.active &= ~(1u << 4);
    tick({swipe(1), swipe(2), swipe(3), swipe(4)});
    check(same(push(1), Vec3{0, 40, 0} + knock * 13) && race.items.drive(1).action.began, "swipe: kart push and hop 40");
    check(same(push(2), Vec3{0, 45, 0} + knock * 13), "swipe: bike hop 45");
    check(!race.items.status(3).action.active() && same(push(3), {}), "swipe: a star kart takes nothing");
    check(!race.items.status(4).action.active() && same(push(4), {}), "swipe: an inactive racer takes nothing");
    bool neutral = true;
    for (unsigned i : {0u, 5u, 6u, 11u})
        neutral = neutral && !race.items.status(i).action.active() && same(push(i), {}) && !race.items.drive(i).action.locked;
    check(neutral, "swipe: racers without a hit keep driving");
    check(race.items.hits().empty(), "swipe: not an item hit");
    // The next update and a repeat during the swipe add nothing; the swipe runs on.
    tick({swipe(1)});
    check(same(push(1), {}) && race.items.status(1).action.frame() == 2, "swipe: one push, a repeat is refused");
    // Without a knock (a hit from elsewhere) only the hop remains, and a blast refuses a swipe.
    race.active |= 1u << 4;
    race.items.courseHit(5, action::explosion);
    tick({});
    tick({swipe(5), {4, action::sideSwipe, 25}});
    check(race.items.status(5).action.id() == action::explosion && !race.items.drive(5).action.began &&
              same(push(5), {}),
          "swipe: refused under a blast");
    check(same(push(4), {0, 40, 0}), "swipe: no knock, hop only");
}

// kartParam.bin rows for vehicles 0 and 1, vehicle 1 with a mega scale of 2.2 and a shrunk scale
// of 0.5 (+0x184, +0x188).
std::vector<std::uint8_t> kartTable() {
    std::vector<std::uint8_t> table(4 + 2 * 396);
    table[3] = 2;
    const auto put = [&](std::size_t at, float value) {
        const auto bits = std::bit_cast<std::uint32_t>(value);
        for (unsigned i = 0; i < 4; ++i) table[at + i] = std::uint8_t(bits >> (24 - 8 * i));
    };
    put(4 + 396 + 0x184, 2.2f);
    put(4 + 396 + 0x188, .5f);
    return table;
}

// A crush reaches the kart's physics through drive() on the update the view shows it: the hit
// update shows 1 and drives 0.8, and every later drive is the next update's view. The travel
// scale is the larger of Y and the shrunk scale. A respawn ends the press at once.
void pressTiming() {
    Race mega({.held = [] {
                  std::array<Item, 12> held{};
                  held.fill(Item::none);
                  held[0] = Item::megaMushroom;
                  return held;
              }()},
              false, kartTable());
    mega.park(0);
    mega.frame.racers[1].pose[3] = 100, mega.frame.racers[1].pose[7] = 100;
    mega.buttons(1);
    unsigned guard = 0;
    while (!mega.items.status(1).press.active() && guard++ < 20) mega.buttons(0);
    check(mega.items.status(1).press.remaining == 500, "the mega crush presses for 500");
    check(mega.items.view().status[1].pressY == 1, "the hit update shows the kart unpressed");
    check(mega.items.drive(1).pressY == .8f && mega.items.drive(1).travelScale == .8f,
          "the hit update drives the next one at 0.8");
    mega.frame.racers[1].pose[3] = 20000;  // out of the mega kart's reach
    std::vector<float> ys;
    bool coherent = true, travel = true;
    for (unsigned t = 0; t < 520; ++t) {
        const auto drive = mega.items.drive(1);
        mega.buttons(0);
        const float shown = mega.items.view().status[1].pressY;
        coherent = coherent && shown == drive.pressY;
        travel = travel && drive.travelScale == std::max(drive.pressY, .5f);
        ys.push_back(shown);
    }
    check(coherent, "each drive is the press the next view shows");
    check(travel, "the travel scale is the larger of Y and the shrunk scale");
    check(ys[0] == .8f && ys[1] == .6f && std::abs(ys[2] - .4f) < 1e-6f && ys[3] == .3f && ys[498] == .3f &&
              ys[499] == 1 && ys[519] == 1,
          "the press falls to 0.3, holds and releases with its counter");
    check(mega.items.drive(1).pressY == 1 && mega.items.drive(1).travelScale == 1, "an unpressed kart drives at 1");

    Race again({}, false, kartTable());
    again.buttons(0);
    again.items.courseHit(1, action::crush14);
    again.buttons(0);
    again.buttons(0);
    check(again.items.view().status[1].pressY < 1 && again.items.drive(1).pressY < 1, "pressed before the respawn");
    again.items.respawn(1);
    check(again.items.status(1).press.y == 1 && !again.items.status(1).press.active() &&
              again.items.drive(1).pressY == 1 && again.items.drive(1).travelScale == 1,
          "a respawn ends the press and its drive");
    again.buttons(0);
    check(again.items.view().status[1].pressY == 1 && again.items.drive(1).pressY == 1, "and it stays unpressed");
}

// The CPU item handler driving the real item world, as the scene connects them.
struct CpuHolder {
    Race race;
    cpu::ItemControl control;
    std::array<ItemControl, 12> controls{};
    cpu::ItemSituation situation{.racers = 12, .humans = {}};
    unsigned presses = 0;
    explicit CpuHolder(Item item) : race({.held = [item] {
        std::array<Item, 12> held{};
        held.fill(Item::none);
        held[1] = item;
        return held;
    }()}) {}
    cpu::ItemCommand tick(unsigned place = 6) {
        const auto out = race.items.equipped(1);
        const cpu::ItemHolderView view{race.items.held(1).item, race.items.roulette(1).spinning, out.item, out.count};
        race.frame.racers[1].place = place;
        situation.place = place;
        const auto command = control.update(view, situation, race.random);
        controls[1] = command.control();
        presses += command.press;
        race.items.step(race.frame, race.active, controls, race.random, true);
        return command;
    }
};

void cpuItems() {
    {
        // A triple: the first press attaches the whole set, then each use releases one.
        CpuHolder cpu(Item::tripleRed);
        unsigned ticks = 0;
        while (cpu.race.items.equipped(1).count == 0 && ticks < 10) cpu.tick(), ++ticks;
        check(cpu.race.items.equipped(1).item == Item::redShell && cpu.race.items.equipped(1).count == 3,
              "CPU attaches the red triple as three red shells");
        check(cpu.presses == 1, "one press attaches the set");
        // Without a course the shells soon fall away, so count the releases.
        std::vector<unsigned> counts{3};
        while (cpu.race.items.held(1).item != Item::none && ticks < 2000) {
            cpu.tick(), ++ticks;
            if (const unsigned n = cpu.race.items.equipped(1).count; n != counts.back()) counts.push_back(n);
        }
        check(cpu.race.items.held(1).item == Item::none && counts == std::vector<unsigned>{3, 2, 1, 0},
              "CPU fires the three one at a time");
        check(cpu.presses == 4, "four presses for a triple, got " + std::to_string(cpu.presses));
    }
    {
        // In first place a CPU throws backward: the raw stick Y of 0 reaches the item world.
        CpuHolder cpu(Item::greenShell);
        bool aimed = false;
        for (unsigned t = 0; t < 400 && cpu.race.items.held(1).item != Item::none; ++t)
            aimed |= cpu.tick(1).aim < 0;
        check(aimed && cpu.race.items.held(1).item == Item::none, "CPU in first throws its shell backward");
        const auto& things = cpu.race.items.things();
        check(things.size() == 1 && things[0].heading.z < 0, "the shell leaves behind the kart");
    }
    {
        // A single banana trails from the press and leaves when the button is let go.
        CpuHolder cpu(Item::banana);
        bool trailed = false;
        for (unsigned t = 0; t < 400 && cpu.race.items.held(1).item != Item::none; ++t) {
            cpu.tick();
            trailed |= cpu.race.items.equipped(1).item == Item::banana;
        }
        check(trailed && cpu.race.items.held(1).item == Item::none && cpu.presses == 1, "CPU drops its banana");
    }
}

// A stream whose next draws give these bounded values, in order.
cpu::Random drawing(std::initializer_list<std::pair<unsigned, unsigned>> draws) {
    for (std::uint64_t seed = 1;; ++seed) {
        cpu::Random random{seed};
        bool match = true;
        for (const auto& [bound, value] : draws) match = match && random.below(bound) == value;
        if (match) return {seed};
    }
}

unsigned drawsBetween(std::uint64_t from, std::uint64_t to) {
    cpu::Random walk{from};
    unsigned n = 0;
    while (walk.state != to && n < 16) walk.next(), ++n;
    return n;
}

// One CPU item handler on its own, fed the way CpuField feeds it.
struct Handler {
    cpu::ItemControl control;
    cpu::ItemHolderView holder;
    cpu::ItemSituation situation{.place = 6, .racers = 12, .humans = {}, .cpuMode = 2};
    cpu::Random random{1};
    unsigned draws = 0;  // by the last tick
    cpu::ItemCommand tick() {
        const auto before = random.state;
        const auto command = control.update(holder, situation, random);
        draws = drawsBetween(before, random.state);
        return command;
    }
    // Updates until the button, at most limit, counting this one as 1. 0 when it never presses.
    unsigned untilPress(unsigned limit) {
        for (unsigned n = 1; n <= limit; ++n)
            if (tick().press) return n;
        return 0;
    }
};

// 0x807346C4 and the hold state 0x807350E4.
void cpuHold() {
    struct Case {
        unsigned mode, roll;
        bool held;
    };
    for (const auto& c : {Case{0, 0, false}, Case{1, 24, true}, Case{1, 25, false}, Case{2, 59, true}, Case{2, 60, false}}) {
        const std::string name = "mode " + std::to_string(c.mode) + " roll " + std::to_string(c.roll);
        for (const Item item : {Item::greenShell, Item::banana}) {
            Handler h;
            h.holder.held = item;
            h.situation.cpuMode = c.mode;
            h.situation.frontGroup = true;
            h.random = drawing({{100, c.roll}});
            const auto first = h.tick();
            check(h.draws == 1 && first.press == c.held, name + ": one hold draw, held " + std::to_string(c.held));
            const auto second = h.tick();
            // Held: the hold state presses and decides (one draw below 100 off the ends). Not held:
            // the use state's entry draws its delay.
            check(second.press == c.held && h.draws == 1, name + ": the next update");
        }
    }
    {
        Handler h;
        h.holder.held = Item::greenShell;
        h.tick();
        check(h.draws == 0, "outside the front group no hold draw, whatever the place");
        h.tick();
        check(h.draws == 1, "and the use state follows");
    }
    {
        // In first place the hold state throws backward at once: press, then the backward state.
        Handler h;
        h.holder.held = Item::banana;
        h.situation = {.place = 1, .racers = 12, .humans = {}, .cpuMode = 2, .frontGroup = true};
        h.random = drawing({{100, 0}});
        check(h.tick().press, "first place holds");
        h.situation.correcting = true;
        bool pressing = true, aimed = false;
        for (unsigned n = 0; n < 50; ++n) {
            const auto command = h.tick();
            pressing = pressing && command.press && h.draws == 0;
            aimed |= command.aim != 0;
        }
        check(pressing && !aimed, "a correction keeps the button held without deciding");
        h.situation.correcting = false;
        const auto release = h.tick();
        const auto backward = h.tick();
        check(release.press && release.aim == 0 && h.draws == 0 && backward.press && backward.aim < 0,
              "then it decides backward without a draw and aims on the next update");
        h.holder.held = Item::none;
        check(!h.tick().press && h.tick().aim < 0, "the backward state holds the aim for three updates");
    }
    {
        // An empty inventory never ends the hold state on its own; a respawn's idle request does.
        Handler h;
        h.holder.held = Item::greenShell;
        h.situation.frontGroup = true;
        h.random = drawing({{100, 0}});
        h.tick();
        h.holder.held = Item::none;
        bool pressing = true;
        for (unsigned n = 0; n < 200; ++n) pressing = pressing && h.tick().press;
        check(pressing, "the hold state presses with nothing left to decide");
        h.control.respawn();
        check(!h.tick().press && h.draws == 0, "a respawn returns it to idle");
    }
    {
        // A front-group banana in the item world: held from the first update, then released.
        CpuHolder cpu(Item::banana);
        cpu.situation.frontGroup = true;
        cpu.situation.cpuMode = 2;
        cpu.race.random = drawing({{100, 0}});
        bool held = true, trailed = false;
        for (unsigned t = 0; t < 2; ++t) {
            held = held && cpu.tick().press;
            trailed |= cpu.race.items.equipped(1).item == Item::banana;
        }
        const bool released = !cpu.tick().press;
        check(held && trailed && released && cpu.race.items.held(1).item == Item::none &&
                  cpu.race.items.equipped(1).item == Item::none,
              "a held banana trails while pressed and is let go after the decision");
    }
}

// The mushroom entry 0x80734E0C with 0x8073BA78, its update 0x80734EE4 and exit 0x807350D0.
void cpuMushroom() {
    // An idle update that requests the mushroom state, then the entry with the given stream.
    auto entered = [](Item item, unsigned mode, cpu::Random random) {
        Handler h;
        h.holder.held = item;
        h.situation.shortcutMode = mode;
        h.holder.usable = false;  // no countdown, only the entry
        h.tick();
        h.random = random;
        h.tick();
        return h;
    };
    struct Case {
        Item item;
        unsigned mode, roll;
        unsigned draws;
        bool flag;
    };
    for (const auto& c : {Case{Item::mushroom, 0, 0, 1, false}, Case{Item::mushroom, 1, 49, 2, true},
                          Case{Item::mushroom, 1, 50, 2, false}, Case{Item::mushroom, 2, 0, 1, true},
                          Case{Item::tripleMushroom, 1, 0, 2, true}, Case{Item::goldenMushroom, 1, 0, 2, false},
                          Case{Item::goldenMushroom, 2, 0, 1, false}}) {
        const auto h = entered(c.item, c.mode, drawing({{200, 7}, {100, c.roll}}));
        const std::string name = "item " + std::to_string(unsigned(c.item)) + " mode " + std::to_string(c.mode) +
                                 " roll " + std::to_string(c.roll);
        check(h.draws == c.draws && h.control.shortcut() == c.flag, name + ": draws and shortcut flag");
    }
    {
        // Mode 1 draws right after the delay, from the same stream.
        cpu::Random twin = drawing({{200, 7}, {100, 3}});
        const auto h = entered(Item::mushroom, 1, twin);
        twin.below(200), twin.below(100);
        check(h.random.state == twin.state, "the shortcut draw follows the delay draw");
    }
    {
        // A single mushroom: the press requests idle, whose change clears the flag.
        auto h = entered(Item::mushroom, 2, drawing({{200, 0}}));
        h.holder.usable = true;
        check(h.tick().press && h.control.shortcut(), "a zero delay uses on the next update");
        h.tick();
        check(!h.control.shortcut(), "the mushroom exit clears the flag");
    }
    // Delay d uses on the d + 1th counted update. A paused, corrected or inactive update does not count.
    struct Timing {
        const char* name;
        void (*hold)(Handler&, bool);
    };
    for (const auto& t : {Timing{"pause", [](Handler& h, bool on) { h.situation.pauseCountdown = on; }},
                          Timing{"correction", [](Handler& h, bool on) { h.situation.correcting = on; }},
                          Timing{"item activity", [](Handler& h, bool on) { h.holder.usable = !on; }}}) {
        auto h = entered(Item::mushroom, 0, drawing({{200, 5}}));
        h.holder.usable = true;
        t.hold(h, true);
        bool idle = true;
        for (unsigned n = 0; n < 10; ++n) idle = idle && !h.tick().press;
        t.hold(h, false);
        check(idle && h.untilPress(20) == 6, std::string("a ") + t.name + " stops the countdown");
    }
    {
        // Early use (0x8073EBF8): the flag, a switch this update and descriptor setting1 2.
        auto flagged = entered(Item::goldenMushroom, 2, drawing({{200, 150}}));
        auto plain = entered(Item::mushroom, 0, drawing({{200, 150}}));
        auto shortcut = entered(Item::mushroom, 2, drawing({{200, 150}}));
        for (auto* h : {&flagged, &plain, &shortcut}) {
            h->holder.usable = true;
            h->tick();
            h->situation.useHere = true;
        }
        check(!flagged.tick().press, "a golden mushroom has no flag for an early use");
        check(!plain.tick().press, "no early use without the flag");
        check(shortcut.tick().press, "the flag uses early at a setting1 2 descriptor");
    }
    {
        // A repeating item waits 80 more counted updates after each use, early or not.
        auto h = entered(Item::tripleMushroom, 2, drawing({{200, 0}}));
        h.holder.usable = true;
        h.tick();
        check(h.untilPress(100) == 81, "the next press of a triple 81 updates later");
        h.situation.useHere = true;
        check(h.tick().press, "an early use");
        h.situation.useHere = false;
        check(h.untilPress(100) == 81, "restarts the repeat delay");
    }
    {
        // A respawn requests idle for the next update: nothing drawn, the flag kept until then.
        auto h = entered(Item::mushroom, 2, drawing({{200, 150}}));
        const auto before = h.random.state;
        h.control.respawn();
        check(h.random.state == before && h.control.shortcut(), "a respawn itself changes nothing");
        h.tick();
        check(h.draws == 0 && !h.control.shortcut(), "its state change runs the mushroom exit");
        h.tick();
        check(h.draws == 1 && h.control.shortcut(), "and the idle update enters the mushroom again");
    }
}

// Contacts that break or set off objects while the object list is being walked, and cloud
// passes. Without a course the objects keep their height. Every object resolves one contact,
// the list keeps its order and ids, held objects leave the chain when they go and no blast
// comes back. None of it draws a random number.
struct Contact : Race {
    using State = RaceItems::Thing::State;
    explicit Contact(std::initializer_list<std::pair<unsigned, Item>> held, bool teams = false, bool battle = false)
        : Race(rules(held, teams, battle)) {
        for (auto& racer : frame.racers) racer.grounded = true;
    }
    static ItemRules rules(std::initializer_list<std::pair<unsigned, Item>> held, bool teams, bool battle) {
        ItemRules r;
        r.battle = battle;
        for (const auto& [racer, item] : held) r.held[racer] = item;
        if (teams) {
            std::array<std::uint8_t, 12> sides{};
            for (unsigned i = 0; i < sides.size(); ++i) sides[i] = std::uint8_t(i % 2);
            r.teams = sides;
        }
        return r;
    }
    // A kart at a point, facing along a level direction.
    void put(unsigned racer, Vec3 at, Vec3 forward = {0, 0, 1}) {
        frame.racers[racer].pose = {forward.z, 0, forward.x, at.x, 0, 1, 0, at.y, -forward.x, 0, forward.z, at.z};
    }
    Vec3 at(unsigned racer) const {
        const auto& m = frame.racers[racer].pose;
        return {m[3], m[7], m[11]};
    }
    std::vector<std::uint32_t> ids() const {
        std::vector<std::uint32_t> out;
        for (const auto& t : items.things()) out.push_back(t.id);
        return out;
    }
    unsigned hits(ItemObject kind, unsigned victim) const {
        unsigned n = 0;
        for (const auto& h : items.hits()) n += h.kind == kind && h.victim == victim;
        return n;
    }
    bool any(ItemObject kind, State state) const {
        for (const auto& t : items.things())
            if (t.kind == kind && t.state == state) return true;
        return false;
    }
};

void orbitVictim() {
    using State = Contact::State;
    // A trailing banana spins a kart whose three green shells circle it. The hit breaks the
    // shells while the touch pass is still walking the list; another kart's banana after them
    // comes through unchanged.
    Contact race({{1, Item::tripleGreen}, {2, Item::banana}, {3, Item::banana}});
    race.buttons(1u << 2);
    race.buttons(1u << 2 | 1u << 1);
    race.buttons(1u << 2 | 1u << 3);
    const auto out = race.ids();
    check(out.size() == 5 && race.items.equipped(1).count == 3, "orbit victim: five objects out");
    race.put(1, race.items.things()[0].position - Vec3{0, 31, 0});
    const auto random = race.random.state;
    race.buttons(1u << 2 | 1u << 3);
    check(race.hits(ItemObject::banana, 1) == 1 && race.items.hits().size() == 1 &&
              race.items.hits()[0].owner == 2 && race.items.hits()[0].action == action::spin,
          "orbit victim: one spin from the touched banana");
    check(race.ids() == std::vector<std::uint32_t>{out.back()} && race.items.things()[0].state == State::trailing &&
              race.items.things()[0].owner == 3,
          "orbit victim: shells and banana gone, the other banana still trails");
    check(race.items.equipped(1).count == 0 && race.items.held(1).item == Item::none &&
              race.items.equipped(2).count == 0 && race.items.held(2).item == Item::none &&
              race.items.equipped(3).count == 1,
          "orbit victim: chains and inventories follow");
    check(race.random.state == random, "orbit victim: no draws");
}

void powVictims() {
    using State = Contact::State;
    // A POW wave spins the racers ahead from inside the object update; racer 1 has three red
    // shells circling and racer 8, behind, trails a banana listed after the wave.
    Contact race({{1, Item::tripleRed}, {5, Item::pow}, {8, Item::banana}});
    race.buttons(1u << 1);
    race.buttons(1u << 5);
    race.buttons(1u << 8);
    const auto banana = race.ids().back();
    const auto random = race.random.state;
    for (unsigned t = 0; t < 70; ++t) race.buttons(1u << 8);
    bool once = race.items.hits().size() == 5;
    for (unsigned i = 0; i < 5; ++i) once = once && race.hits(ItemObject::pow, i) == 1;
    check(once, "POW: one spin for each racer ahead");
    check(race.ids() == std::vector<std::uint32_t>{banana} && race.items.things()[0].state == State::trailing,
          "POW: the circling shells break, the banana behind still trails");
    check(race.items.equipped(1).count == 0 && race.items.held(1).item == Item::none,
          "POW: the victim holds nothing");
    check(race.random.state == random, "POW: no draws");
}

void blueVictim() {
    // A blue shell goes off on a leader with three green shells circling, the thrower beside it.
    Contact race({{0, Item::tripleGreen}, {4, Item::blueShell}, {8, Item::banana}});
    race.buttons(1u << 0);
    race.buttons(1u << 4);
    race.buttons(1u << 4 | 1u << 8);
    const auto banana = race.ids().back();
    check(race.ids().size() == 5, "blue: five objects out");
    race.put(0, race.at(4) + Vec3{0, 90, 150});
    race.buttons(1u << 8);  // the thrower lets go
    for (unsigned t = 0; t < 4; ++t) race.buttons(1u << 8);
    // Before the blast enters, a shell circling the leader reaches the thrower.
    const auto blue = [&] {
        unsigned n = 0;
        for (const auto& h : race.items.hits()) n += h.kind == ItemObject::blueShell;
        return n;
    };
    check(race.hits(ItemObject::blueShell, 0) == 1 && race.hits(ItemObject::blueShell, 4) == 1 && blue() == 2,
          "blue: one blast each for the leader and the thrower beside it");
    const auto total = race.items.hits().size();
    for (unsigned t = 0; t < 90; ++t) race.buttons(1u << 8);
    check(race.items.hits().size() == total && race.ids() == std::vector<std::uint32_t>{banana},
          "blue: no further hits, the banana still out");
}

void heldBomb() {
    using State = Contact::State;
    // A kart drives into a bomb another kart still holds.
    Contact race({{2, Item::bomb}});
    race.buttons(1u << 2);
    check(race.any(ItemObject::bomb, State::trailing), "held bomb: trails");
    race.put(6, race.items.things()[0].position - Vec3{0, 41, 0});
    race.buttons(1u << 2);
    check(race.hits(ItemObject::bomb, 6) == 1 && race.items.hits().size() == 1,
          "held bomb: the kart that touched it is blasted at once");
    check(race.items.things().size() == 1 && race.any(ItemObject::bomb, State::blast),
          "held bomb: goes off where it trailed");
    check(race.items.equipped(2).count == 0 && race.items.held(2).item == Item::none,
          "held bomb: no longer held");
    race.buttons(0);
    check(race.hits(ItemObject::bomb, 2) == 1 && race.items.hits().size() == 2,
          "held bomb: its holder is blasted on the next update");
    bool back = false;
    for (unsigned t = 0; t < 90; ++t) {
        race.buttons(t % 2 ? 1u << 2 : 0);
        back = back || race.any(ItemObject::bomb, State::moving) || race.any(ItemObject::bomb, State::resting);
    }
    check(!back && race.items.things().empty() && race.items.hits().size() == 2,
          "held bomb: the blast does not come back or hit again");
}

// The view of a blast: its own update count from the touch that set it off and its owner's team,
// at the model's size. The blast lives through update 85.
void blastView() {
    for (const bool teams : {false, true})
        for (const unsigned holder : {2u, 3u}) {
            const std::string label = std::string(teams ? "team" : "solo") + " blast view of racer " + std::to_string(holder);
            Contact race({{holder, Item::bomb}}, teams);
            race.buttons(1u << holder);
            race.put(6, race.items.things()[0].position - Vec3{0, 41, 0});
            race.buttons(1u << holder);
            auto blast = [&]() -> std::optional<ItemObjectView> {
                for (const auto& object : race.items.view().objects)
                    if (object.blast) return object;
                return std::nullopt;
            };
            const auto first = blast();
            check(first && first->kind == ItemObject::bomb && first->age == 0 && first->scale == 1, label + ": starts");
            check(first && first->team == (teams ? holder % 2 + 1 : 0), label + ": owner's team");
            float last = first ? first->age : -1;
            unsigned shown = 1;
            while (blast()) {
                race.buttons(0);
                if (const auto now = blast()) {
                    check(now->age == last + 1, label + ": one frame per update");
                    last = now->age;
                    ++shown;
                }
            }
            check(last == 85 && shown == 86, label + ": shown to age 85, " + std::to_string(shown) + " updates");
        }
}

void shellOnBomb() {
    using State = Contact::State;
    // A green shell breaks on a bomb racer 2 holds. The shell is 50 short of the bomb and 160
    // short of racer 2 when they meet.
    Contact race({{0, Item::greenShell}, {2, Item::bomb}});
    race.put(0, {30000, 0, 0});
    race.put(2, {30000, 0, 405});
    race.buttons(1u << 2);
    race.buttons(1u << 2 | 1u << 0);
    race.buttons(1u << 2);  // the shell leaves on the lift
    check(race.any(ItemObject::greenShell, State::moving), "shell on bomb: thrown");
    race.buttons(1u << 2);
    check(race.items.hits().empty() && !race.any(ItemObject::greenShell, State::moving) &&
              race.any(ItemObject::bomb, State::blast),
          "shell on bomb: the shell breaks and sets the bomb off");
    check(race.items.equipped(2).count == 0 && race.items.held(2).item == Item::none,
          "shell on bomb: no longer held");
    for (unsigned t = 0; t < 5; ++t) race.buttons(1u << 2);
    check(race.hits(ItemObject::bomb, 0) == 1 && race.hits(ItemObject::bomb, 2) == 1 && race.items.hits().size() == 2,
          "shell on bomb: its blast reaches both karts once");
    bool back = false;
    for (unsigned t = 0; t < 90; ++t) {
        race.buttons(1u << 2);
        back = back || race.any(ItemObject::bomb, State::moving) || race.any(ItemObject::bomb, State::resting);
    }
    check(!back && race.items.things().empty() && race.items.hits().size() == 2,
          "shell on bomb: the blast does not come back or hit again");
}

void lostBomb() {
    using State = Contact::State;
    // A held bomb shaken loose by a hit falls where it was and leaves the chain. Dropped
    // objects have no owner grace here, so it may go off on its holder, but only once.
    Contact race({{2, Item::bomb}});
    race.buttons(1u << 2);
    check(race.items.courseHit(2, action::spin), "lost bomb: course hit");
    check(race.items.equipped(2).count == 0 && race.items.things().size() == 1 &&
              race.any(ItemObject::bomb, State::moving),
          "lost bomb: loose at once");
    race.buttons(1u << 2);
    check(race.items.held(2).item == Item::none, "lost bomb: inventory empty");
    bool blasted = false, back = false;
    for (unsigned t = 0; t < 120; ++t) {
        race.buttons(t % 2 ? 1u << 2 : 0);
        blasted = blasted || race.any(ItemObject::bomb, State::blast);
        back = back || (blasted && !race.any(ItemObject::bomb, State::blast) && !race.items.things().empty());
    }
    check(race.hits(ItemObject::bomb, 2) <= 1 && race.items.hits().size() <= 1 && !back && race.items.things().empty(),
          "lost bomb: at most one blast, which does not come back");
}

// ---------------------------------------------------------------- blast contact phase

// A KCL with one floor triangle (0,0,0), (4000,0,0), (0,0,4000) in a single 8192 cell.
std::vector<std::uint8_t> floorKcl() {
    std::vector<std::uint8_t> b(0x200);
    const auto put32 = [&](std::size_t at, std::uint32_t v) {
        for (unsigned i = 0; i < 4; ++i) b[at + i] = std::uint8_t(v >> (24 - 8 * i));
    };
    const auto putF = [&](std::size_t at, float v) { put32(at, std::bit_cast<std::uint32_t>(v)); };
    const auto put16 = [&](std::size_t at, std::uint16_t v) { b[at] = std::uint8_t(v >> 8), b[at + 1] = std::uint8_t(v); };
    const std::size_t vertices = 0x40, normals = 0x4c, prisms = 0x7c, tree = 0x8c;
    put32(0, vertices), put32(4, normals), put32(8, prisms - 0x10), put32(12, tree);
    putF(16, 300);
    for (unsigned i = 0; i < 3; ++i) putF(20 + 4 * i, -1000), put32(32 + 4 * i, 0xffffe000u);
    put32(44, 13), put32(48, 0), put32(52, 0);
    const float s = 0.70710678f;
    const float n[4][3] = {{0, 1, 0}, {0, 0, -1}, {-1, 0, 0}, {s, 0, s}};
    for (unsigned k = 0; k < 4; ++k)
        for (unsigned i = 0; i < 3; ++i) putF(normals + 12 * k + 4 * i, n[k][i]);
    putF(prisms, 4000 * s);
    put16(prisms + 6, 0), put16(prisms + 8, 1), put16(prisms + 10, 2), put16(prisms + 12, 3);
    put32(tree, 0x80000004u);
    put16(tree + 6, 1), put16(tree + 8, 0);
    b.resize(tree + 16);
    return b;
}

// The scale of a blast after its update f (0x8079ED1C): 1.3 for a bomb, plus 3.12 per update to 36.
float blastScale(unsigned f, float rest = 1.3f) {
    float scale = rest;
    for (unsigned i = 0; i <= f; ++i)
        if (scale < 36) scale = std::min(36.f, scale + 3.12f);
    return scale;
}

// Bombs dropped onto a level floor and left to rest, karts parked far from them.
struct Floor : Contact {
    std::vector<std::uint8_t> kcl = floorKcl();
    native::course::CoursePhysics physics{kcl};

    explicit Floor(std::initializer_list<std::pair<unsigned, Item>> held, bool battle = false)
        : Contact(held, false, battle) {
        items.useCourse(physics);
        for (unsigned i = 0; i < 12; ++i) put(i, far(i));
    }
    static Vec3 far(unsigned racer) { return {50000.f + 5000.f * float(racer), 0, 0}; }
    // The racer drops its bomb behind it at the point and drives away; the bomb's position.
    Vec3 drop(unsigned racer, Vec3 at) {
        put(racer, at);
        buttons(1u << racer);
        buttons(0);
        put(racer, far(racer));
        for (unsigned t = 0; t < 3; ++t) buttons(0);
        return things(racer).position;
    }
    const RaceItems::Thing& things(unsigned owner) const {
        for (const auto& t : items.things())
            if (t.owner == owner) return t;
        return items.things().front();
    }
    std::optional<ItemObjectView> view(std::uint32_t id) const {
        for (const auto& object : items.view().objects)
            if (object.id == id) return object;
        return std::nullopt;
    }
    // The hits the next update adds.
    std::vector<ItemHit> next() {
        const std::size_t before = items.hits().size();
        buttons(0);
        return {items.hits().begin() + std::ptrdiff_t(before), items.hits().end()};
    }
    // The racer at the closest distance along +x from the point at which a blast of this scale reaches it.
    float edge(unsigned racer, Vec3 center, float scale) {
        const float radius = 29.f * scale;
        float x = 0;
        for (; x < 3000; x += .25f) {
            put(racer, center + Vec3{x, -41, 0});
            if (hullGap(frame.racers[racer].pose, 1, 1, center, radius) >= 0) break;
        }
        put(racer, far(racer));
        return x;
    }
};

bool only(const std::vector<ItemHit>& hits, unsigned victim, int actionId, unsigned owner) {
    return hits.size() == 1 && hits[0].victim == victim && hits[0].action == actionId && hits[0].owner == owner &&
           hits[0].kind == ItemObject::bomb;
}

// The blast's update count, scale and contact radius from the update that enters it, and the
// action a kart touching it takes by count: explosion through 29, spin through 41, then nothing.
void blastPhase() {
    using State = Contact::State;
    Floor race({{2, Item::bomb}});
    const Vec3 bomb = race.drop(2, {1000, 0, 1000});
    const auto id = race.things(2).id;
    check(race.things(2).state == State::resting && race.things(2).grace > 0, "phase: the bomb rests in its grace");
    // Its owner within grace passes it; the kart that touches it takes a blast on that update.
    race.put(2, bomb - Vec3{0, 41, 0});
    race.put(6, bomb - Vec3{0, 41, 0});
    auto hits = race.next();
    const auto* thing = &race.things(2);
    check(only(hits, 6, action::explosion, 2), "phase: the touch blasts the kart at once, not the owner");
    check(thing->id == id && thing->state == State::blast && thing->entered && thing->age == 0 &&
              thing->blastScale == blastScale(0) && thing->grace == 0,
          "phase: entered and grown once on the touch's update");
    check(race.view(id) && race.view(id)->blast && race.view(id)->age == 0, "phase: shown from frame 0");
    hits = race.next();
    check(only(hits, 2, action::explosion, 2), "phase: the owner's grace went with the touch");
    race.put(2, Floor::far(2));
    race.put(6, Floor::far(6));
    // Boundaries: racer 7 is just inside the radius of update k + 1 and racer 8 just outside it.
    constexpr unsigned k = 4;
    const float in = race.edge(7, bomb, blastScale(k + 1)) - .25f, out = race.edge(8, bomb, blastScale(k + 1));
    check(race.edge(7, bomb, blastScale(k)) <= in, "phase: racer 7 starts outside update " + std::to_string(k));
    race.put(7, bomb + Vec3{in, -41, 0});
    race.put(8, bomb + Vec3{out, -41, 0});
    // Update f's touch sees the blast as update f - 1 left it.
    std::vector<unsigned> first(12, 0);
    for (unsigned f = 2; f <= 90; ++f) {
        if (f == 20) race.put(9, bomb + Vec3{0, -41, 300});     // later entry, still a blast
        if (f == 31) race.put(10, bomb + Vec3{0, -41, -300});   // after update 29: a spin
        if (f == 42) race.put(11, bomb + Vec3{300, -41, 300});  // the last update with collision
        if (f == 43) race.put(5, bomb + Vec3{-300, -41, 300});  // collision gone
        hits = race.next();
        thing = &race.things(2);
        const bool alive = !race.items.things().empty() && thing->id == id;
        if (f <= 85) check(alive && thing->age == f && thing->blastScale == blastScale(f),
                           "phase: one update per tick at " + std::to_string(f));
        for (const auto& h : hits) {
            if (!first[h.victim]) first[h.victim] = f;
            const int want = f - 1 < 30 ? action::explosion : action::spin;
            check(h.action == want && h.owner == 2, "phase: action by update count at " + std::to_string(f));
        }
        if (f == 85) check(race.view(id) && race.view(id)->age == 85, "phase: last seen at 85");
    }
    check(first[7] == k + 2 && first[8] == k + 3,
          "phase: radius boundary, " + std::to_string(first[7]) + " " + std::to_string(first[8]));
    check(first[9] == 20 && first[10] == 31 && first[11] == 42 && first[5] == 0,
          "phase: later entries take the count's action until collision goes");
    check(race.items.things().empty() && !race.view(id), "phase: removed after update 85");
    for (unsigned i = 0; i < 12; ++i)
        check(race.hits(ItemObject::bomb, i) <= 1, "phase: one start per kart, " + std::to_string(i));
}

// The other entries: a shell sets the bomb off on its update, the fuse on the next one, a
// blue shell's dive too. None of them blasts a kart by itself, and no blast updates twice.
void blastEntries() {
    using State = Contact::State;
    {
        Floor race({{0, Item::greenShell}, {2, Item::bomb}});
        const Vec3 bomb = race.drop(2, {1000, 0, 1000});
        race.put(0, bomb + Vec3{0, -41, -400});
        race.buttons(1u << 0);
        race.buttons(0);
        race.put(0, Floor::far(0));
        unsigned t = 0;
        while (race.things(2).state != State::blast && t++ < 40) race.buttons(0);
        const auto& thing = race.things(2);
        check(thing.state == State::blast && thing.entered && thing.age == 0 && thing.blastScale == blastScale(0) &&
                  race.items.hits().empty(),
              "shell entry: entered on the shell's update with no kart hit");
    }
    {
        Floor race({{2, Item::bomb}});
        const Vec3 bomb = race.drop(2, {1000, 0, 1000});
        while (race.things(2).state == State::resting) race.buttons(0);
        const auto& thing = race.things(2);
        const auto id = thing.id;
        check(thing.state == State::blast && !thing.entered && race.view(id) && !race.view(id)->blast &&
                  race.view(id)->age == 180,
              "fuse entry: set off after its own update and still drawn as a bomb");
        // Until it enters, a kart touching it takes the bomb's own contact.
        race.put(6, bomb - Vec3{0, 41, 0});
        const auto hits = race.next();
        check(only(hits, 6, action::explosion, 2) && thing.entered && thing.age == 0 &&
                  thing.blastScale == blastScale(0),
              "fuse entry: entered once on the next update");
    }
    {
        Contact race({{4, Item::blueShell}});
        race.put(4, {0, 0, 0});
        race.put(0, {0, 0, 3000});
        race.buttons(1u << 4);
        race.buttons(0);
        bool pending = false, entered = false, early = false;
        for (unsigned t = 0; t < 200 && !entered; ++t) {
            const auto before = race.items.hits().size();
            race.buttons(0);
            for (const auto& thing : race.items.things()) {
                if (thing.state != State::blast) continue;
                if (!thing.entered) pending = true, early = early || race.items.hits().size() != before;
                else entered = thing.age == 0 && thing.blastScale == blastScale(0, 1);
            }
        }
        check(entered && !early, "blue entry: enters at count 0 from its own scale, hitting nothing before");
        check(pending || race.hits(ItemObject::blueShell, 0) == 0, "blue entry: a dive enters on the next update");
        for (unsigned t = 0; t < 3; ++t) race.buttons(0);
        check(race.hits(ItemObject::blueShell, 0) == 1, "blue entry: its blast reaches the leader");
    }
}

// Several karts and blasts, immunity, the active mask, action priority, inventory losses and a pause.
void blastRules() {
    Floor race({{2, Item::bomb}, {3, Item::bomb}, {4, Item::tripleBanana}, {9, Item::star}});
    const Vec3 a = race.drop(2, {1000, 0, 1000}), b = race.drop(3, {1000, 0, 2600});
    const auto ida = race.things(2).id, idb = race.things(3).id;
    race.put(4, {3000, 0, 500});
    race.buttons(1u << 4);
    race.buttons(1u << 9);  // a star
    // Two karts touch bomb a on one update: both blasted, one blast.
    race.put(6, a - Vec3{0, 41, 0});
    race.put(7, a + Vec3{20, -41, 0});
    race.put(8, b - Vec3{0, 41, 0});
    auto hits = race.next();
    check(hits.size() == 3 && race.hits(ItemObject::bomb, 6) == 1 && race.hits(ItemObject::bomb, 7) == 1 &&
              race.hits(ItemObject::bomb, 8) == 1,
          "rules: every kart on a bomb is blasted on the touch");
    check(race.things(2).id == ida && race.things(3).id == idb && race.things(2).entered && race.things(3).entered,
          "rules: two blasts, ids kept");
    for (const unsigned racer : {6u, 7u, 8u}) race.put(racer, Floor::far(racer));
    // Racer 10, facing across, sits where both blasts reach at once: one start, credited to the
    // first blast in the list. The star kart stays out of ramming reach.
    const Vec3 middle = (a + b) * .5f - Vec3{0, 41, 0};
    race.active &= ~(1u << 11);
    race.put(11, middle - Vec3{500, 0, 0});  // inactive
    race.put(9, middle + Vec3{500, 0, 0});   // a star
    race.items.courseHit(5, action::shellHit);
    race.put(5, middle);  // already hopping from a shell
    std::vector<ItemHit> both;
    for (unsigned t = 0; t < 30 && !race.hits(ItemObject::bomb, 10); ++t) {
        if (t == 8) race.put(10, middle, {1, 0, 0});
        both = race.next();
    }
    std::erase_if(both, [](const ItemHit& h) { return h.victim != 10; });
    check(race.hits(ItemObject::bomb, 10) == 1 && both.size() == 1 && both[0].owner == 2,
          "rules: one start in two blasts, from the first in the list");
    check(race.hits(ItemObject::bomb, 5) == 1, "rules: a blast replaces a shell hit");
    check(race.hits(ItemObject::bomb, 9) == 0 && race.hits(ItemObject::bomb, 11) == 0,
          "rules: no start on a star kart or an inactive one");
    // Losing an inventory leaves the blasts alone: the banana chain drops among them.
    const auto age = race.things(2).age;
    race.items.courseHit(4, action::explosion);
    race.items.courseHit(2, action::explosion);
    check(race.items.held(4).item == Item::none && race.things(2).id == ida && race.things(2).entered &&
              race.things(2).age == age && race.things(3).id == idb,
          "rules: inventory loss leaves the blasts");
    // A pause holds them; the inactive kart is blasted once active again.
    for (unsigned t = 0; t < 5; ++t) race.step(false, false);
    check(race.things(2).age == age && race.things(3).age == age, "rules: a pause holds the count");
    race.active |= 1u << 11;
    race.next();
    check(race.hits(ItemObject::bomb, 11) == 1 && race.things(2).age == age + 1, "rules: active again, blasted");
    for (unsigned t = 0; t < 100; ++t) race.next();
    unsigned bombs = 0;
    for (const auto& thing : race.items.things()) bombs += thing.kind == ItemObject::bomb;
    check(bombs == 0, "rules: both blasts end");
    for (unsigned i = 0; i < 12; ++i)
        check(race.hits(ItemObject::bomb, i) <= 1, "rules: one start per kart, " + std::to_string(i));
}

// In a battle a blast replaces no running action (ActionGate::battle) and starts none once the
// stage has ended. A refused start logs no hit, and the bomb still goes off.
void battleBlasts() {
    using State = Contact::State;
    Floor race({{2, Item::bomb}, {3, Item::bomb}}, true);
    const Vec3 a = race.drop(2, {1000, 0, 1000}), b = race.drop(3, {1000, 0, 2600});
    race.items.courseHit(6, action::shellHit);
    race.put(6, a - Vec3{0, 41, 0});
    race.put(7, a + Vec3{20, -41, 0});
    race.next();
    check(race.things(2).entered && race.hits(ItemObject::bomb, 7) == 1 && race.hits(ItemObject::bomb, 6) == 0,
          "battle: a blast passes a kart already hit and starts on a free one");
    for (const unsigned racer : {6u, 7u}) race.put(racer, Floor::far(racer));
    race.items.endBattleStage();
    race.put(8, b - Vec3{0, 41, 0});
    race.next();
    check(race.things(3).state == State::blast && race.hits(ItemObject::bomb, 8) == 0,
          "battle: after the stage ends the touch sets the bomb off and starts nothing");
}

// Objects that leave the course, end their life or finish their effect go without a blast.
void quietRemovals() {
    Contact race({{2, Item::bomb}, {3, Item::greenShell}, {5, Item::pow}});
    race.buttons(1u << 2 | 1u << 3);
    race.buttons(1u << 5);
    bool blast = false;
    for (unsigned t = 0; t < 200; ++t) {
        race.buttons(0);
        for (const auto& object : race.items.view().objects) blast = blast || object.blast;
    }
    check(!blast && race.items.things().empty() && race.hits(ItemObject::bomb, 2) == 0,
          "removals: falling bomb and shell and the spent POW leave no blast");
}

void releasedSiblings() {
    // A shell let go from a triple passes the two still circling its owner while its owner grace
    // lasts, thrown ahead or back from any point of the orbit.
    for (const float stick : {0.f, -1.f}) {
        int broken = -1;
        for (unsigned wait = 0; wait < 53 && broken < 0; ++wait) {
            Contact race({{1, Item::tripleGreen}});
            race.put(1, {200000, 0, 0});  // clear of the other karts
            race.aim(1, true, stick);
            for (unsigned t = 0; t <= wait; ++t) race.aim(1, false, stick);
            race.aim(1, true, stick);
            bool kept = race.items.equipped(1).count == 2 && race.items.held(1).count == 2;
            for (unsigned t = 0; t < 24 && kept; ++t) {
                race.aim(1, false, stick);
                kept = race.items.equipped(1).count == 2 && race.items.held(1).count == 2;
            }
            if (!kept) broken = int(wait);
        }
        check(broken < 0, std::string("released shell ") + (stick < 0 ? "back" : "ahead") +
                              ": siblings kept, broke after waiting " + std::to_string(broken));
    }
}

// Equipped objects leave the inventory on the update they go, whichever racer index takes them
// and in whichever part of the update. None of it draws a random number.
void equippedLosses() {
    for (const auto& [holder, user] : {std::pair{1u, 5u}, std::pair{7u, 2u}}) {
        const std::string label = "lightning " + std::to_string(user) + " on " + std::to_string(holder) + ": ";
        Contact race({{holder, Item::tripleGreen}, {user, Item::lightning}});
        race.buttons(1u << holder);
        race.buttons(0);
        check(race.items.held(holder).count == 3 && race.items.equipped(holder).count == 3, label + "three out");
        const auto random = race.random.state;
        race.buttons(1u << user);
        const auto view = race.items.view();
        check(race.items.equipped(holder).count == 0 && race.items.held(holder).item == Item::none &&
                  view.racers[holder].item == Item::none && view.racers[holder].count == 0,
              label + "the shells and the slot go on the strike's update");
        check(race.random.state == random, label + "no draws");
    }
    {
        // A POW wave from the object update.
        Contact race({{1, Item::tripleRed}, {5, Item::pow}});
        race.buttons(1u << 1);
        race.buttons(1u << 5);
        bool same = false, hit = false;
        for (unsigned t = 0; t < 80 && !hit; ++t) {
            race.buttons(0);
            const auto view = race.items.view();
            for (const auto& h : view.hits) hit = hit || (h.kind == ItemObject::pow && h.victim == 1);
            same = hit && race.items.held(1).item == Item::none && view.racers[1].item == Item::none &&
                   race.items.equipped(1).count == 0;
        }
        check(same, "POW: the slot empties on the wave's update");
    }
    {
        // A kart touching one of three circling shells takes that one only.
        Contact race({{1, Item::tripleGreen}});
        race.put(1, {200000, 0, 0});
        race.buttons(1u << 1);
        race.put(6, race.items.things()[0].position - Vec3{0, 31, 0});
        race.buttons(0);
        const auto view = race.items.view();
        check(race.hits(ItemObject::greenShell, 6) == 1 && race.items.equipped(1).count == 2 &&
                  race.items.held(1).count == 2 && view.racers[1].count == 2,
              "touched shell: two left on the same update");
    }
    {
        // A heavy hit empties an equipped inventory at once.
        Contact race({{2, Item::tripleBanana}});
        race.buttons(1u << 2);
        check(race.items.courseHit(2, action::explosion) && race.items.held(2).item == Item::none &&
                  race.items.equipped(2).count == 0,
              "heavy hit: equipped bananas and slot gone at once");
    }
    {
        // On an inventory still in its slot the drop waits for the timer: one at 7, 5 and 3.
        Race race({.boxes = true, .tripleMushrooms = 1u << 2});
        check(race.items.courseHit(2, action::explosion) && race.items.held(2).count == 3, "drop: starts");
        std::vector<unsigned> counts;
        for (unsigned t = 0; t < 7; ++t) {
            race.step(false);
            counts.push_back(race.items.held(2).count);
        }
        check(counts == std::vector<unsigned>{3, 3, 2, 2, 1, 1, 0} && race.items.held(2).item == Item::none,
              "drop: one at a time");
    }
    {
        // The last release empties the slot on its update.
        Contact race({{2, Item::banana}});
        race.buttons(1u << 2);
        race.buttons(1u << 2);
        check(race.items.equipped(2).count == 1 && race.items.held(2).count == 1, "banana: held out");
        race.buttons(0);
        check(race.items.equipped(2).count == 0 && race.items.held(2).item == Item::none &&
                  race.items.view().racers[2].item == Item::none,
              "banana: released on the lift, slot empty at once");
    }
}

// Thunder clouds moved only by the kart contacts handed to each update. The racers stand far
// apart, so no item reaches another kart.
struct Clouds : Race {
    std::vector<KartContact> bumps;
    unsigned cloudless{};
    explicit Clouds(ItemRules rules, bool retro = false) : Race(rules, retro) {}
    static ItemRules on(std::initializer_list<unsigned> racers, ItemRules rules = {}) {
        for (const unsigned racer : racers) rules.held[racer] = Item::thunderCloud;
        return rules;
    }
    // One update with these bumps and item buttons.
    void tick(std::vector<KartContact> contacts = {}, unsigned held = 0) {
        bumps = std::move(contacts);
        items.step(frame, active, held, random, true, {}, {bumps, cloudless});
    }
    void run(unsigned updates) {
        for (unsigned t = 0; t < updates; ++t) tick();
    }
    int holder() const { return items.clouds().empty() ? -1 : int(items.clouds().front().holder); }
    std::vector<ItemHit> events(ItemHit::Event event) const {
        std::vector<ItemHit> out;
        for (const auto& h : items.hits())
            if (h.event == event) out.push_back(h);
        return out;
    }
};
using Event = ItemHit::Event;

void cloudWaits() {
    // A cloud first passes on its sixth update, then 45 updates after each pass. A pass moves it
    // once: the kart it reached cannot pass it on in the same update, in either contact order.
    for (const bool reached : {false, true}) {
        const std::string label = std::string("cloud waits") + (reached ? ", onward bump first: " : ": ");
        Clouds race(Clouds::on({1}));
        const auto random = race.random.state;
        const std::vector<KartContact> bumps =
            reached ? std::vector<KartContact>{{4, 7}, {1, 4}} : std::vector<KartContact>{{1, 4}, {4, 7}};
        unsigned first = 0;
        for (unsigned t = 1; t <= 6 && !first; ++t) {
            race.tick(bumps);
            if (race.holder() != 1) first = t;
        }
        const auto passes = race.events(Event::cloudPass);
        check(first == 6 && race.holder() == 4 && passes.size() == 1 && passes[0].tick == 6 && passes[0].owner == 1 &&
                  passes[0].victim == 4 && passes[0].action == -1 && passes[0].kind == ItemObject::cloud,
              label + "first pass on update " + std::to_string(first));
        unsigned next = 0;
        for (unsigned t = 7; t < 100 && !next; ++t) {
            race.tick({{4, 1}});
            if (race.holder() != 4) next = t;
        }
        const auto& cloud = race.items.clouds().front();
        check(next == 51 && cloud.age == 51 && cloud.elapsed == 51 && cloud.passes == 2 && cloud.passer == 4,
              label + "next pass 45 updates later, on " + std::to_string(next));
        check(race.random.state == random, label + "no draws");
    }
}

void cloudElapsed() {
    {
        // Unpassed, it strikes its holder on update 600, crediting the holder.
        Clouds race(Clouds::on({1}));
        race.run(599);
        check(race.items.clouds().size() == 1 && race.events(Event::cloudStrike).empty(), "cloud: out for 599");
        race.tick();
        const auto strikes = race.events(Event::cloudStrike);
        check(strikes.size() == 1 && strikes[0].tick == cloudFrames && strikes[0].owner == 1 && strikes[0].victim == 1 &&
                  race.items.clouds().empty() && !race.items.view().status[1].cloud,
              "cloud: strikes its unpassed holder at 600");
    }
    {
        // A pass brings elapsed back to 480, counted on the update of the pass, so the strike comes
        // 119 updates later (PAL drift/pal-shell: pass 6428, strike 6547). The passer is credited.
        Clouds race(Clouds::on({1}));
        race.run(519);
        race.tick({{1, 2}});
        const auto& cloud = race.items.clouds().front();
        check(race.holder() == 2 && cloud.elapsed == 481 && cloud.age == 520, "cloud late pass: elapsed back to 481");
        race.run(118);
        check(race.events(Event::cloudStrike).empty(), "cloud late pass: no strike after 118");
        race.tick();
        const auto strikes = race.events(Event::cloudStrike);
        check(strikes.size() == 1 && strikes[0].tick == 639 && strikes[0].owner == 1 && strikes[0].victim == 2,
              "cloud late pass: strikes 119 updates after the pass and credits the passer");
    }
    for (const unsigned at : {598u, 599u}) {
        // Passes stop once elapsed reaches 598.
        Clouds race(Clouds::on({1}));
        race.run(at - 1);
        race.tick({{1, 2}});
        check((race.holder() == 2) == (at == 598),
              "cloud cutoff: a bump on update " + std::to_string(at) + (at == 598 ? " passes" : " does not pass"));
    }
    {
        // At most 255 passes, however often it is bumped.
        Clouds race(Clouds::on({1}));
        for (unsigned t = 1; t < 20000 && !race.items.clouds().empty(); ++t) {
            const unsigned held = unsigned(race.holder());
            race.tick({{held, held == 1 ? 2u : 1u}});
        }
        const auto passes = race.events(Event::cloudPass);
        const auto strikes = race.events(Event::cloudStrike);
        check(passes.size() == 255 && passes.back().tick == 6 + 254 * 45 && strikes.size() == 1 &&
                  strikes[0].tick == passes.back().tick + 119,
              "cloud: 255 passes at most, got " + std::to_string(passes.size()));
    }
}

void cloudTeams() {
    // PAL keeps a cloud from teammates; Retro Rewind passes it to them too.
    for (const bool retro : {false, true}) {
        const std::string label = retro ? "Retro teams: " : "PAL teams: ";
        ItemRules rules = Clouds::on({1});
        std::array<std::uint8_t, 12> teams{};
        for (unsigned i = 0; i < teams.size(); ++i) teams[i] = std::uint8_t(i % 2);
        rules.teams = teams;
        Clouds race(rules, retro);
        race.run(5);
        race.tick({{1, 3}});
        check((race.holder() == 3) == retro, label + (retro ? "passes to a teammate" : "not to a teammate"));
        if (!retro) {
            race.tick({{1, 2}});
            check(race.holder() == 2, label + "passes to the other team");
        }
    }
}

void cloudGuards() {
    // Past its first 30 updates a cloud leaves a Star, Mega or Bullet kart, or one the scene names
    // cloudless, without striking. No cloud moves to such a kart.
    for (const Item power : {Item::star, Item::megaMushroom, Item::bulletBill}) {
        const std::string label = "cloud guard " + std::to_string(unsigned(power)) + ": ";
        ItemRules rules = Clouds::on({1});
        rules.held[2] = rules.held[3] = power;
        Clouds race(rules);
        const auto random = race.random.state;
        race.tick({}, 1u << 3);
        race.run(4);
        race.tick({{1, 3}});
        check(race.holder() == 1, label + "never moves to it");
        race.tick({{1, 2}});
        check(race.holder() == 2, label + "moves to a kart before it uses one");
        race.tick({}, 1u << 2);
        race.run(22);
        check(race.holder() == 2, label + "stays through age 30");
        race.tick();
        check(race.items.clouds().empty() && race.events(Event::cloudStrike).empty() &&
                  !race.items.view().status[2].cloud,
              label + "gone at age 31");
        check(race.random.state == random, label + "no draws");
    }
    {
        Clouds race(Clouds::on({1}));
        race.cloudless = 1u << 2;
        race.run(5);
        race.tick({{1, 2}});
        check(race.holder() == 1, "cloudless: never moves to it");
        race.cloudless = 1u << 1;
        race.run(24);
        check(race.holder() == 1, "cloudless: stays through age 30");
        race.tick();
        check(race.items.clouds().empty() && race.events(Event::cloudStrike).empty(), "cloudless: gone at age 31");
    }
    {
        // A holder the scene leaves out of the item update, such as a falling kart, keeps it.
        Clouds race(Clouds::on({1}));
        race.active = 0xfff & ~(1u << 1);
        race.run(cloudFrames);
        check(race.events(Event::cloudStrike).size() == 1, "inactive holder: struck at 600");
    }
}

void cloudStrikes() {
    // PAL and Retro Rewind's regular type shrink for 612 and hold the kart for 72 updates with
    // action 17. Retro Rewind's default type makes the holder Mega for 450 updates instead.
    struct Case {
        bool retro;
        unsigned type;
    };
    for (const auto [retro, type] : {Case{false, 0}, Case{false, 1}, Case{true, 0}, Case{true, 1}}) {
        const bool mega = retro && type == 0;
        const std::string label = std::string(retro ? "Retro" : "PAL") + " cloud type " + std::to_string(type) + ": ";
        ItemRules rules = Clouds::on({1});
        rules.cloudType = type;
        rules.held[2] = Item::tripleGreen;
        Clouds race(rules, retro);
        race.tick({}, 1u << 2);
        race.run(4);
        race.tick({{1, 2}});
        check(race.holder() == 2 && race.items.equipped(2).count == 3, label + "passed to a kart with three shells out");
        race.run(cloudFrames - 7);
        race.tick();
        const auto strikes = race.events(Event::cloudStrike);
        const auto& status = race.items.status(2);
        check(strikes.size() == 1 && strikes[0].tick == cloudFrames && strikes[0].owner == 1 && strikes[0].victim == 2,
              label + "strikes at 600");
        if (mega) {
            check(strikes[0].action == -1 && status.mega == 450 && status.shrink == 0 &&
                      race.items.equipped(2).count == 3 && race.items.drive(2).mega,
                  label + "Mega, the shells kept, driving from the next update");
            // The strike's own update is the first of 450 Mega rows; the kart drives Mega on the
            // 449 updates after it.
            unsigned big = 1, driven = 1;
            for (race.tick(); race.items.status(2).mega; race.tick()) ++big, driven += race.items.drive(2).mega;
            check(big == 450, label + "Mega for " + std::to_string(big));
            check(driven == 449 && !race.items.drive(2).mega, label + "drives Mega through its last row");
        } else {
            check(strikes[0].action == action::cloudStrike && status.shrink == 612 && !status.mega &&
                      race.items.equipped(2).count == 0 && race.items.held(2).item == Item::none &&
                      race.items.view().racers[2].item == Item::none,
                  label + "shrinks and loses the shells on the same update");
            // The strike's update is the first of 612 shrink rows; action 17 still holds for 72.
            unsigned held = race.items.drive(2).action.locked, small = 1;
            for (race.tick(); race.items.status(2).shrink; race.tick()) ++small, held += race.items.drive(2).action.locked;
            check(held == 72, label + "held for " + std::to_string(held));
            check(small == 612, label + "shrunk for " + std::to_string(small));
        }
    }
}

void cloudContacts() {
    {
        // A kart bumping two others in one update hands its cloud to the first only.
        Clouds race(Clouds::on({1}));
        race.run(5);
        race.tick({{1, 2}, {1, 3}, {2, 3}});
        check(race.holder() == 2 && race.events(Event::cloudPass).size() == 1, "two bumps: one pass");
    }
    {
        // Two clouds bumped together swap, each moving once.
        Clouds race(Clouds::on({1, 4}));
        race.run(5);
        race.tick({{1, 4}, {4, 1}});
        const auto clouds = race.items.clouds();
        check(clouds.size() == 2 && clouds[0].holder == 4 && clouds[1].holder == 1 &&
                  race.events(Event::cloudPass).size() == 2,
              "two clouds: swap");
    }
    {
        // Only a contact moves it: bumped karts side by side keep it, the contact's partner takes it.
        Clouds race(Clouds::on({1}));
        race.frame.racers[2].pose = race.frame.racers[1].pose;
        race.frame.racers[2].pose[3] += 100;
        race.frame.racers[1].state.bumped = race.frame.racers[2].state.bumped = true;
        race.run(10);
        check(race.holder() == 1, "contacts: bumped neighbours without a contact keep it");
        race.tick({{1, 9}});
        check(race.holder() == 9, "contacts: the partner takes it");
    }
}

unsigned total(const RaceItems::Weights& row) {
    unsigned sum = 0;
    for (const auto weight : row) sum += weight;
    return sum;
}
unsigned choices(const RaceItems::Weights& row) {
    return unsigned(std::ranges::count_if(row, [](std::uint16_t weight) { return weight != 0; }));
}
constexpr bool strong(Item item) {
    // Category 2 (ItemProperties +0xc), which Basic weights by zero.
    switch (item) {
        case Item::blueShell: case Item::lightning: case Item::star: case Item::goldenMushroom: case Item::megaMushroom:
        case Item::bulletBill: case Item::tripleRed: case Item::tripleBanana: return true;
        default: return false;
    }
}

// A racer parked on the first box at a place takes it, then updates without presses until the
// award. updates is 0 when no roulette started or it never ended.
struct Spin {
    Item decided{Item::none};
    std::vector<Item> shown;
    unsigned updates{};
};
Spin spin(RaceItems& items, RaceFrame frame, unsigned racer, unsigned place, cpu::Random& random) {
    frame.racers[racer].pose[3] = 0, frame.racers[racer].pose[7] = 100;
    frame.racers[racer].place = place;
    items.step(frame, 0xfff, 0, random, true);
    Spin result;
    result.decided = items.roulette(racer).decided;
    for (unsigned update = 1; update <= 400 && items.roulette(racer).spinning; ++update) {
        result.shown.push_back(items.roulette(racer).shown);
        items.step(frame, 0xfff, 0, random, true);
        if (!items.roulette(racer).spinning) result.updates = update + 1;
    }
    return result;
}

// The slot file with every place of table 0 holding only the item, at 10.
std::vector<std::uint8_t> onlyInTable0(Item only) {
    auto slot = slotFile();
    const unsigned places = slot[1];
    for (unsigned item = 0; item < itemKinds; ++item)
        for (unsigned p = 0; p < places; ++p) slot[3 + item * places + p] = item == unsigned(only) ? 10 : 0;
    return slot;
}

void itemModes() {
    // 0x807BA9D8 by category: banana is 0, red shell and triple mushroom 1, star and Bullet Bill 2.
    check(itemWeight(75, Item::banana, 0) == 75 && itemWeight(75, Item::banana, 1) == 19 &&
              itemWeight(0, Item::banana, 1) == 0 && itemWeight(75, Item::banana, 2) == 600 &&
              itemWeight(255, Item::banana, 2) == 2040,
          "category 0 weights");
    check(itemWeight(50, Item::redShell, 1) == 50 && itemWeight(65, Item::tripleMushroom, 2) == 17 &&
              itemWeight(0, Item::redShell, 2) == 0 && itemWeight(1, Item::redShell, 2) == 1,
          "category 1 weights");
    check(itemWeight(10, Item::star, 0) == 10 && itemWeight(10, Item::star, 1) == 40 &&
              itemWeight(255, Item::bulletBill, 1) == 1020 && itemWeight(255, Item::star, 2) == 0,
          "category 2 weights");
    check(itemWeight(42, Item::star, 3) == 42, "other modes keep the byte");

    // Every table but the special rows takes the mode. The synthetic tables hold mushrooms at 10.
    Race race;
    for (unsigned mode = 0; mode < 3; ++mode) {
        RaceItems items(race.route, race.slot, race.flow, false, {.itemMode = mode});
        const unsigned mushrooms = mode == 0 ? 10 : mode == 1 ? 3 : 80;
        bool weighted = true, special = true;
        for (unsigned t = 0; t < 5; ++t)
            for (const auto& row : items.weights(t))
                weighted = weighted && row[unsigned(Item::mushroom)] == mushrooms && total(row) == mushrooms;
        for (const auto& row : items.weights(5))
            special = special && std::ranges::all_of(row, [](std::uint16_t w) { return w == 10; });
        check(weighted && special, "mode " + std::to_string(mode) + " weights");
    }

    // Basic leaves a row of stars without weight: the draw still takes its number and gives a
    // mushroom, the empty icon pool shows one, and the stream stays where Recommended leaves it.
    const auto stars = onlyInTable0(Item::star);
    std::array<std::uint64_t, 3> states{};
    for (const unsigned mode : {0u, 2u}) {
        RaceItems items(race.route, stars, race.flow, false, {.itemMode = mode});
        cpu::Random random{0x542d304d};
        const auto result = spin(items, race.frame, 0, 1, random);
        const Item expected = mode ? Item::mushroom : Item::star;
        check(result.decided == expected && items.held(0).item == expected && result.updates,
              "stars under mode " + std::to_string(mode));
        check(mode == 0 || std::ranges::all_of(result.shown, [](Item i) { return i == Item::mushroom; }),
              "an empty pool shows mushrooms");
        states[mode] = random.state;
    }
    check(states[0] == states[2], "a zero-weight draw keeps the stream");

    // A single icon (Retro Rewind shows the row at the place) neither loops nor stalls, whether
    // the decided item is that icon (the player, table 0) or not (a CPU, table 1's mushrooms).
    const auto bananas = onlyInTable0(Item::banana);
    for (const unsigned racer : {0u, 4u}) {
        RaceItems items(race.route, bananas, race.flow, true, {.itemMode = 1});
        cpu::Random random{0x542d304d};
        const auto result = spin(items, race.frame, racer, racer + 1, random);
        const Item expected = racer ? Item::mushroom : Item::banana;
        // Once stopping, the roulette turns to the decided item before awarding it.
        const auto turn = std::ranges::find_if(result.shown, [](Item i) { return i != Item::banana; });
        check(result.updates && result.updates <= 215 && items.held(racer).item == expected &&
                  std::all_of(turn, result.shown.end(), [&](Item i) { return i == expected; }),
              "single icon roulette for racer " + std::to_string(racer));
    }
}

void itemSetups() {
    const auto is = [](const ItemSetup& s, unsigned human, unsigned cpu, unsigned mode, bool boxes) {
        return s.humanTable == human && s.cpuTable == cpu && s.mode == mode && s.boxes == boxes;
    };
    for (unsigned setting = 0; setting < 5; ++setting) {
        const std::string label = " with item setting " + std::to_string(setting);
        const unsigned mode = setting < 3 ? setting : 0;
        check(is(itemSetup({.itemSetting = setting}), 0, 1, 0, true), "Grand Prix" + label);
        check(is(itemSetup({.trial = Trial::solo, .itemSetting = setting}), 0, 1, 0, true), "Time Trial" + label);
        check(is(itemSetup({.round = 1, .seriesRaces = 4, .itemSetting = setting}), 2, 3, mode, setting != 3),
              "VS" + label);
        check(is(itemSetup({.battle = Battle::balloon, .itemSetting = setting}), 6, 7, mode, true), "Balloon" + label);
        check(is(itemSetup({.battle = Battle::coin, .itemSetting = setting}), 8, 9, mode, true), "Coin Runners" + label);
    }
}

void noItems() {
    // VS with None: no box shows or is taken, the special ones included, and nothing draws.
    Race race;
    auto route = race.route;
    route.objects.push_back(route.objects[0]);
    route.objects[1].settings[1] = route.objects[1].settings[2] = 1;
    for (const bool boxes : {true, false}) {
        RaceItems items(route, race.slot, race.flow, false, {.boxes = boxes, .humanTable = 2, .cpuTable = 3});
        RaceFrame frame = race.frame;
        for (const unsigned racer : {0u, 1u}) frame.racers[racer].pose[3] = 0, frame.racers[racer].pose[7] = 100;
        cpu::Random random{0x542d304d};
        bool spun = false, shown = false;
        for (unsigned i = 0; i < 400; ++i) {
            items.step(frame, 0xfff, i % 3 == 0 ? 3 : 0, random, true);
            spun = spun || items.roulette(0).spinning || items.roulette(1).spinning;
            for (const auto& box : items.view().boxes) shown = shown || box.visible;
        }
        const bool idle = !spun && !shown && random.state == 0x542d304d && items.held(0).item == Item::none &&
                          items.held(1).item == Item::none;
        check(boxes ? spun && shown : idle, boxes ? "VS boxes with items" : "VS boxes with None");
    }
}

// The item tables of a game's common archive (and Retro Rewind's overlay) by item mode.
void tables(const char* common, const char* assets) {
    auto shared = native::loadArchive(common);
    const bool retro = std::string_view(assets) != "-";
    if (retro)
        for (auto& [name, bytes] : native::loadArchive(assets)) shared.insert_or_assign(name, std::move(bytes));
    const auto& slot = shared.at(retro ? "ItemSlotRR.bin" : "ItemSlot.bin");
    const std::string edition = retro ? "Retro: " : "PAL: ";
    Race race;
    const auto row = [&](unsigned mode, unsigned table, unsigned place) {
        return RaceItems(race.route, slot, race.flow, retro, {.itemMode = mode}).weights(table)[place - 1];
    };

    // Recommended keeps every byte: each race and battle row weighs 200.
    bool raw = true;
    for (const unsigned t : {0u, 1u, 2u, 3u, 4u, 6u, 7u, 8u, 9u}) {
        const RaceItems items(race.route, slot, race.flow, retro);
        for (const auto& weights : items.weights(t)) raw = raw && total(weights) == 200;
    }
    check(raw, edition + "Recommended rows weigh 200");
    check(row(0, 0, 1)[unsigned(Item::banana)] == (retro ? 50 : 75), edition + "Grand Prix first place bananas");

    // The player's first place in VS under Basic: bananas 75 to 600 of 1129, from three items.
    const auto first = row(2, 2, 1);
    check(first[unsigned(Item::banana)] == 600 && first[unsigned(Item::greenShell)] == 520 && total(first) == 1129 &&
              choices(first) == 3,
          edition + "VS Basic first place");

    // Totals by Recommended, Frantic and Basic, the same for both games on the VS tables.
    struct Expected {
        unsigned table, place;
        std::array<unsigned, 3> totals;
    };
    std::vector<Expected> expected{{2, 1, {200, 171, 1129}}, {3, 1, {200, 179, 1052}}, {2, 10, {200, 605, 17}},
                                   {2, 12, {200, 755, 4}},   {3, 12, {200, 655, 128}}};
    if (retro)
        expected.insert(expected.end(), {{0, 1, {200, 138, 1171}}, {1, 12, {200, 725, 7}}, {6, 3, {200, 479, 28}},
                                         {7, 3, {200, 479, 28}}, {8, 3, {200, 479, 28}}, {9, 3, {200, 479, 28}}});
    else
        expected.insert(expected.end(), {{0, 1, {200, 182, 1013}}, {1, 12, {200, 670, 127}}, {6, 3, {200, 470, 29}},
                                         {7, 3, {200, 336, 195}}, {8, 3, {200, 455, 32}}, {9, 3, {200, 302, 237}}});
    for (const auto& e : expected)
        for (unsigned mode = 0; mode < 3; ++mode)
            check(total(row(mode, e.table, e.place)) == e.totals[mode],
                  edition + "table " + std::to_string(e.table) + " place " + std::to_string(e.place) + " mode " +
                      std::to_string(mode));

    // The special rows never change, and rows 13 to 16 are empty.
    bool special = true;
    for (unsigned r = 1; r <= 16; ++r)
        for (unsigned mode = 1; mode < 3; ++mode) special = special && row(mode, 5, r) == row(0, 5, r);
    check(special && total(row(0, 5, 6)) == 200 && total(row(0, 5, 13)) == 0, edition + "special rows");

    const auto vs = [&](unsigned mode, const CourseRoute& route = {}) {
        return RaceItems(route.objects.empty() ? race.route : route, slot, race.flow, retro,
                         {.humanTable = 2, .cpuTable = 3, .itemMode = mode});
    };
    // Tenth in VS under Basic draws the only choice, the triple mushroom. Retro Rewind shows that
    // row alone; PAL shows every item of the table.
    {
        auto items = vs(2);
        cpu::Random random{0x542d304d};
        const auto result = spin(items, race.frame, 0, 10, random);
        const bool single = std::ranges::all_of(result.shown, [](Item i) { return i == Item::tripleMushroom; });
        check(result.decided == Item::tripleMushroom && items.held(0).count == 3 && result.updates &&
                  result.updates <= 215 && single == retro,
              edition + "VS Basic tenth place");
    }
    // A CPU in first draws from table 3 but shows table 2's icons, none of category 2 under Basic.
    {
        auto items = vs(2);
        cpu::Random random{0x542d304d};
        const auto result = spin(items, race.frame, 1, 1, random);
        const auto human = items.weights(2);
        const bool pooled = std::ranges::all_of(result.shown, [&](Item i) {
            const auto in = [&](const RaceItems::Weights& w) { return w[unsigned(i)] != 0; };
            return !strong(i) && (retro ? in(human[0]) : std::ranges::any_of(human, in));
        });
        check(items.weights(3)[0][unsigned(result.decided)] != 0 && pooled && result.updates,
              edition + "CPU roulette under Basic");
    }
    // An empty special row gives a mushroom in every mode, from the same stream.
    {
        auto route = race.route;
        route.objects[0].settings[1] = 13;
        std::array<std::uint64_t, 3> states{};
        for (unsigned mode = 0; mode < 3; ++mode) {
            auto items = vs(mode, route);
            cpu::Random random{0x542d304d};
            const auto result = spin(items, race.frame, 0, 1, random);
            check(result.decided == Item::mushroom && items.held(0).item == Item::mushroom,
                  edition + "empty special row mode " + std::to_string(mode));
            states[mode] = random.state;
        }
        check(states[0] == states[1] && states[1] == states[2], edition + "special rows keep the stream");
    }
}

}  // namespace

// Star and Mega (0x80580268, 0x80580B14) count 450 in the item update that uses them. Each kart
// update counts down before it drives (0x805788DC), so the status shows on the use update and
// 449 more while the kart drives with it on the 449 updates after the use. A hit in the item step
// sees the count the kart update just left.
void specialStatus() {
    for (const Item power : {Item::star, Item::megaMushroom}) {
        const bool star = power == Item::star;
        const std::string label = star ? "Star: " : "Mega: ";
        Race race({.held = [&] {
            std::array<Item, 12> held{};
            held.fill(Item::none);
            held[1] = power;
            return held;
        }()});
        const auto shown = [&] { return star ? race.items.view().status[1].star : race.items.status(1).mega > 0; };
        const auto driven = [&] { return star ? race.items.drive(1).star : race.items.drive(1).mega; };
        const auto tick = [&](std::vector<TrafficHit> hits = {}) {
            KartTick karts;
            karts.traffic = hits;
            race.items.step(race.frame, race.active, 0u, race.random, true, {}, karts);
        };
        race.buttons(1u << 1);
        const auto& status = race.items.status(1);
        check((star ? status.star : status.mega) == 450 && shown() && driven() && race.items.drive(1).powered(),
              label + "450 on the use update, driving from the next");
        check((star ? race.items.moved(1).star : race.items.moved(1).mega) == 449, label + "449 after the next kart update");
        unsigned rows = 1, drives = 1;
        for (unsigned t = 1; t < 449; ++t) tick(), rows += shown(), drives += driven();
        check(rows == 449 && drives == 449, label + "449 rows and drives before the last row");
        // The last row: the kart update that follows already drives without it.
        const TrafficHit crush{1, action::crush14, 30};
        tick(star ? std::vector{crush} : std::vector<TrafficHit>{});
        check(shown() && !driven() && !race.items.drive(1).powered(), label + "the 450th row drives nothing");
        if (star) check(!status.action.active(), label + "still invincible on its last row");
        tick(star ? std::vector{crush} : std::vector<TrafficHit>{});
        check(!shown() && !(star ? status.star : status.mega), label + "gone after 450 rows");
        if (star) check(status.action.id() == action::crush14, label + "a crush lands once it is gone");
    }
}

// A synthetic item route: one group of points 1000 apart along +z, the last linking back.
std::vector<RoutePoint> bulletPoints(std::initializer_list<std::int16_t> settings) {
    std::vector<RoutePoint> points;
    for (const auto setting : settings) {
        const auto bits = std::uint16_t(setting);
        points.push_back({{0, 0, 1000.f * float(points.size())}, 10, 0, std::uint8_t(bits >> 8), std::uint8_t(bits)});
    }
    return points;
}

void bulletRide() {
    const auto points = bulletPoints({0, 0, 0, 0, 0});
    const std::vector<RouteGroup> groups{{0, 5, {0, 255, 255, 255, 255, 255}, {0, 255, 255, 255, 255, 255}, 0}};
    const ItemRoute route{points, groups};
    check(route.next(4, 0) == 0 && route.previous(0) == 4 && route.previous(3) == 2 && route.nearest({0, 0, 2400}) == 2,
          "item route: links, previous and nearest");

    // The target place is the start place less the table's gain for the field size, at least 1.
    const auto goal = [&](unsigned place, unsigned racers) {
        BulletRide ride;
        ride.start(route, 1, place, racers);
        return ride.targetPlace();
    };
    check(goal(9, 12) == 4 && goal(6, 12) == 1 && goal(12, 11) == 7 && goal(6, 6) == 4 && goal(2, 4) == 1 &&
              goal(5, 8) == 2,
          "bullet: target place by the field size (5 for 12 racers, not 6)");

    // Durations: an early end after 180 updates at the target place, otherwise after 480, each
    // with 71 updates of ending. The update that ends drives without the bullet.
    const auto run = [&](auto&& placeAt, auto&& cannonAt, const ItemRoute& on = {}, unsigned at = 1) {
        BulletRide ride;
        ride.start(on, at, 9, 12);
        unsigned updates = 1;
        while (ride.update(on, {0, 0, 0}, 0, placeAt(updates), cannonAt(updates)) && updates < 2000) ++updates;
        return updates;
    };
    const auto never = [](unsigned) { return false; };
    check(run([](unsigned) { return 9u; }, never) == 552, "bullet: 481 + 71 updates without gaining places");
    check(run([](unsigned) { return 4u; }, never) == 252, "bullet: 181 + 71 updates at the target place");
    check(run([](unsigned) { return 1u; }, never) == 252, "bullet: first place always ends early");
    check(run([](unsigned u) { return u < 188 ? 5u : 4u; }, never) == 259, "bullet: 188 + 71 when the place comes later");
    check(run([](unsigned u) { return u < 401 ? 9u : 4u; }, never) == 472, "bullet: 401 + 71");
    check(run([](unsigned) { return 9u; }, [](unsigned u) { return u < 600; }) == 671,
          "bullet: a cannon holds off the end, not the finish");
    check(run([](unsigned) { return 4u; }, [](unsigned u) { return u > 200 && u < 300; }) == 252,
          "bullet: a cannon after the end started changes nothing");

    // ITPT +0x12 positive with units digit 1 holds both steps while the bullet heads there.
    for (const auto [setting, holds] : {std::pair<std::int16_t, bool>{1, true}, {11, true}, {121, true}, {10, false},
                                        {-1, false}, {-9, false}, {2, false}}) {
        const auto held = bulletPoints({0, setting, 0});
        const std::vector<RouteGroup> line{{0, 3, {0, 255, 255, 255, 255, 255}, {0, 255, 255, 255, 255, 255}, 0}};
        const unsigned updates = run([](unsigned) { return 4u; }, never, ItemRoute{held, line}, 1);
        check((updates == 2000) == holds, "bullet: setting " + std::to_string(setting) + (holds ? " holds" : " does not hold"));
    }

    // One link per update: within the radius (scale times 50, 700 to 1000) or past the plane
    // across the incoming leg, heights aside.
    for (const auto [scale, inside, outside] :
         {std::tuple{10.f, 699.f, 701.f}, std::tuple{16.f, 799.f, 801.f}, std::tuple{30.f, 999.f, 1001.f}}) {
        auto wide = bulletPoints({0, 0, 0, 0});
        for (auto& p : wide) p.scale = scale;
        const std::vector<RouteGroup> line{{0, 4, {0, 255, 255, 255, 255, 255}, {0, 255, 255, 255, 255, 255}, 0}};
        const ItemRoute r{wide, line};
        BulletRide near, far;
        near.start(r, 2, 9, 12), far.start(r, 2, 9, 12);
        near.update(r, {0, 500, 2000 - inside}, 0, 9, false);
        far.update(r, {0, 0, 2000 - outside}, 0, 9, false);
        check(near.target() == 3 && far.target() == 2, "bullet: radius " + std::to_string(int(scale * 50)));
    }
    {
        BulletRide ride;
        ride.start(route, 1, 9, 12);
        ride.update(route, {5000, 0, 1001}, 0, 9, false);
        check(ride.target() == 2, "bullet: past the plane far to the side");
        ride.update(route, {5000, 0, 3500}, 0, 9, false);
        check(ride.target() == 3, "bullet: one link per update");
        ride.update(route, {5000, 0, 1500}, 0, 9, false);
        check(ride.target() == 3, "bullet: short of the plane and outside the radius stays");
    }
}

// The bullet shows from its use update. Each kart update first runs the ride, and the one that
// ends it already drives without it; items hit the kart from that update's step on.
void bulletStatus() {
    Race race({.held = [] {
        std::array<Item, 12> held{};
        held.fill(Item::none);
        held[0] = Item::bulletBill;
        return held;
    }()});
    const auto tick = [&](std::vector<TrafficHit> hits = {}) {
        KartTick karts;
        karts.traffic = hits;
        race.items.step(race.frame, race.active, 0u, race.random, true, {}, karts);
    };
    race.buttons(1u);
    const auto& status = race.items.status(0);
    check(status.bullet && race.items.drive(0).bullet && race.items.view().status[0].bullet, "bullet: on from its use");
    // First place ends early: 181 updates, then 71.
    unsigned rows = 1, drives = 1;
    for (unsigned t = 1; t < 251; ++t) tick(), rows += status.bullet, drives += race.items.drive(0).bullet;
    check(rows == 251 && drives == 251, "bullet: 251 rows and drives before the last row");
    const TrafficHit crush{0, action::crush14, 30};
    tick({crush});
    check(status.bullet && !race.items.drive(0).bullet && !status.action.active(),
          "bullet: the 252nd row drives without it and is still safe");
    check(!race.items.moved(0).bullet, "bullet: the traffic sees it gone after the next kart update");
    tick({crush});
    check(!status.bullet && status.action.id() == action::crush14, "bullet: gone after 252 rows, a crush lands");
}

int main(int argc, char** argv) {
    bulletRide();
    bulletStatus();
    specialStatus();
    lifecycle();
    inventory();
    emptyWeights();
    rouletteTicks();
    displayPool();
    itemModes();
    itemSetups();
    noItems();
    activity();
    press();
    trafficHits();
    trafficSwipes();
    pressTiming();
    cpuItems();
    cpuHold();
    cpuMushroom();
    orbitVictim();
    powVictims();
    blueVictim();
    heldBomb();
    blastView();
    shellOnBomb();
    lostBomb();
    blastPhase();
    blastEntries();
    blastRules();
    battleBlasts();
    quietRemovals();
    releasedSiblings();
    equippedLosses();
    cloudWaits();
    cloudElapsed();
    cloudTeams();
    cloudGuards();
    cloudStrikes();
    cloudContacts();
    for (int i = 1; i < argc; ++i) {
        const std::string flag = argv[i];
        if (flag == "--geometry" && i + 3 < argc) {
            geometry(argv[i + 1], unsigned(std::atoi(argv[i + 2])), unsigned(std::atoi(argv[i + 3])));
            i += 3;
        } else if (flag == "--decide" && i + 1 < argc) {
            decide(argv[++i]);
        } else if (flag == "--course" && i + 4 < argc) {
            course(argv[i + 1], argv[i + 2], argv[i + 3], unsigned(std::atoi(argv[i + 4])));
            i += 4;
        } else if (flag == "--tables" && i + 2 < argc) {
            tables(argv[i + 1], argv[i + 2]);
            i += 2;
        } else if (flag == "--roulette" && i + 1 < argc) {
            roulette(argv[++i]);
        } else {
            std::printf("Unknown argument %s\n", argv[i]);
            return 2;
        }
    }
    std::printf(failures ? "%d failures\n" : "PASS\n", failures);
    return failures ? 1 : 0;
}
