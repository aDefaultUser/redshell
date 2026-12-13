// Item box, roulette and inventory checks. Without arguments only the self-contained cases run.
// check_items [--geometry FILE HITS CANDIDATES]... [--decide FILE]... [--roulette FILE]...
//             [--course COMMON.szs [MOD_ASSETS.szs|-] COURSE.szs BOXES]...
// --geometry replays a recorded geometry.txt contact trace of item box shape poses, and
// --decide and --roulette replay recorded {pal,retro}-{decide,roulette}.tsv item rows. --course
// loads the item tables and boxes of a course from the supplied archives.
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "archive.hpp"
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
    std::vector<std::uint8_t> slot = slotFile(), flow = flowFile();
    RaceFrame frame;
    cpu::Random random{0x542d304d};
    RaceItems items;

    explicit Race(ItemRules rules = {}) : route(makeRoute()), items(route, slot, flow, false, rules) {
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

}  // namespace

int main(int argc, char** argv) {
    lifecycle();
    inventory();
    emptyWeights();
    activity();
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
