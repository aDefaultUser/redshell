#include "race_scene.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "battle.hpp"
#include "cannon.hpp"
#include "course_assets.hpp"
#include "course_extensions.hpp"
#include "course_objects.hpp"
#include "course_renderer.hpp"
#include "cpu_field.hpp"
#include "cpu_items.hpp"
#include "driver.hpp"
#include "engine_class.hpp"
#include "hud.hpp"
#include "item_presentation.hpp"
#include "laps.hpp"
#include "logic/cup_logic.hpp"
#include "object_renderer.hpp"
#include "race_frame.hpp"
#include "racer_renderer.hpp"
#include "race_timing.hpp"
#include "traffic.hpp"
#include "trial_ghost.hpp"

namespace native::race {
namespace {
using Input = port::license::Input;
using Timing = port::cup::RaceTiming;
using Path = std::filesystem::path;
using course::Position3;

Vec3 vector(Position3 v) { return {v[0], v[1], v[2]}; }
Position3 point(Vec3 v) { return {v.x, v.y, v.z}; }

std::span<const std::uint8_t> courseFile(const course::CourseAssets& assets, std::string_view name) {
    const auto* file = assets.find(name);
    return file ? std::span<const std::uint8_t>(*file) : std::span<const std::uint8_t>{};
}

std::span<const std::uint8_t> commonFile(const course::CourseAssets& assets, const std::string& name) {
    const auto file = assets.common.find(name);
    return file != assets.common.end() ? std::span<const std::uint8_t>(file->second) : std::span<const std::uint8_t>{};
}

struct Entrant {
    course::GridSlot start;
    course::Driver driver;
    LapTracker laps;

    Entrant(const course::CourseAssets& assets, const CourseRoute& route, const course::CoursePhysics& physics,
            const rider::GridEntry& entry, const Selection& selection, bool retro, course::RetroHandling handling,
            course::GridSlot slot, bool automatic, unsigned transmission, unsigned racer)
        : start(slot),
          driver(physics,
                 course::KartGeometry(assets.common.at(std::string(course::vehicleBsp(entry.vehicleId))),
                                      assets.common.at("bikePartsDispParam.bin"), entry.vehicleId,
                                      assets.common.at("kartParam.bin")),
                 course::DriverStats(assets.common.at("kartParam.bin"), assets.common.at("driverParam.bin"),
                                     entry.vehicleId, entry.driverId,
                                     engineClass(selection, retro, route.stage.speedFactor).speed,
                                     transmission, automatic, retro, handling),
                 start.position, start.rotation, racer),
          laps(route, retro) {
        laps.reset(vector(driver.state().position));
    }

    void reset() {
        driver.reset(start.position, start.rotation);
        laps.reset(vector(driver.state().position));
    }

    course::RaceStanding standing() const {
        return {laps.currentLap(), std::uint16_t(std::max(0, laps.checkpoint())), laps.completion()};
    }

    // A battle kart has no laps: the arena's rank stands for the place.
    void updatePose(RacerPose& racer, course::DriverInput input, bool tracked = true) {
        racer.state = driver.state();
        racer.pose = driver.pose();
        for (unsigned w = 0; w < racer.wheels.size(); ++w) {
            racer.wheels[w] = driver.wheels()[w].center;
            racer.tireRadii[w] = driver.wheels()[w].tireRadius;
        }
        racer.steering = input.cpu ? input.cpu->visualStick : input.steering;
        racer.accelerate = input.accelerate;
        racer.brake = input.brake;
        racer.drift = input.drift;
        racer.wheel = input.wheel;
        racer.racing = input.racing;
        racer.grounded = driver.grounded();
        const auto rescue = driver.rescue();
        racer.respawning = rescue == course::Driver::Rescue::lowering || rescue == course::Driver::Rescue::landing;
        if (!tracked) return;
        // A falling kart keeps its sector until relocation, without counting what it falls past.
        if (input.racing && rescue == course::Driver::Rescue::falling)
            laps.hold();
        else if (input.racing)
            laps.update(vector(racer.state.position), vector(racer.state.direction));
        racer.progress = laps.completion();
        racer.lap = unsigned(laps.lap());
        racer.standing = standing();
        if (laps.finished()) racer.finishMs = unsigned(laps.elapsedMs());
    }

    course::CameraPlayer cameraPlayer() const {
        const auto& d = driver.state();
        course::CameraPlayer player;
        player.position = d.position;
        player.forward = d.direction;
        player.up = d.up;
        player.speed = d.speed;
        player.grounded = driver.grounded();
        player.boosting = d.boosting;
        player.boostSlot = d.boostSlot;
        return player;
    }
};

// Time Trial racers share the single start point. A challenge ghost follows the player.
rider::Grid trialGrid(const Selection& selection) {
    rider::Grid grid{};
    grid[0] = {selection.driver, selection.vehicle, selection.costume, 0};
    if (selection.trial == Trial::challenge && selection.recording)
        grid[1] = {selection.recording->driver, selection.recording->vehicle, selection.recording->costume, 0};
    else if (selection.trial == Trial::challenge && selection.ghost)
        grid[1] = {selection.ghost->header.driverId, selection.ghost->header.vehicleId, 0, 0};
    return grid;
}

// Time Trials turn the boxes off and start every entrant with three mushrooms. The tables and
// item mode follow itemSetup.
ItemRules itemRules(const Selection& selection) {
    ItemRules rules;
    rules.cloudType = selection.cloudType;
    const auto setup = itemSetup(selection);
    rules.humanTable = setup.humanTable;
    rules.cpuTable = setup.cpuTable;
    rules.itemMode = setup.mode;
    rules.boxes = setup.boxes;
    rules.battle = selection.battle != Battle::none;
    if (selection.teams) {
        std::array<std::uint8_t, 12> teams{};
        for (unsigned i = 0; i < teams.size(); ++i) teams[i] = std::uint8_t(i % 2);
        rules.teams = teams;
    }
    if (selection.trial != Trial::none) {
        rules.boxes = false;
        rules.tripleMushrooms = (1u << racerCount(selection)) - 1;
    }
    return rules;
}

course::CourseAssets loadAssets(const Path& files, const Path& mod, const Selection& selection) {
    if (selection.battle != Battle::none) return course::loadBattle(files, mod, battleArena(selection, !mod.empty()));
    return course::loadGrandPrix(files, mod, selection.cup, selection.race, selection.variant);
}

// Battles run engine class 0 at 50cc on both editions, without the Retro Rewind class multiplier.
EngineClass roundClass(const Selection& selection, bool retro, float stageFactor) {
    if (selection.battle != Battle::none) return {0, {.8f}, 50};
    return engineClass(selection, retro, stageFactor);
}

Position3 blend(Position3 a, Position3 b, float t) {
    for (unsigned i = 0; i < a.size(); ++i) a[i] = std::lerp(a[i], b[i], t);
    return a;
}

void interpolate(RacerPose& a, const RacerPose& b, float t) {
    auto& s = a.state;
    s.position = blend(s.position, b.state.position, t);
    s.speed = std::lerp(s.speed, b.state.speed, t);
    s.speedRatio = std::lerp(s.speedRatio, b.state.speedRatio, t);
    s.velocity = blend(s.velocity, b.state.velocity, t);
    s.direction = point(normalized(vector(blend(s.direction, b.state.direction, t))));
    // Build an orthonormal chassis frame again after blending its axes.
    const Vec3 forward = normalized(vector(blend(s.forward, b.state.forward, t)));
    const Vec3 right = normalized(cross(vector(blend(s.up, b.state.up, t)), forward));
    const Vec3 up = cross(forward, right);
    s.forward = point(forward);
    s.up = point(up);
    a.pose = {right.x,   up.x,          forward.x, s.position[0], right.y,   up.y,
              forward.y, s.position[1], right.z,   up.z,          forward.z, s.position[2]};
    for (unsigned i = 0; i < a.wheels.size(); ++i) a.wheels[i] = blend(a.wheels[i], b.wheels[i], t);
}

RaceFrame between(const RaceFrame& a, const RaceFrame& b, float t) {
    if (a.shot != b.shot || b.animationTick < a.animationTick) return a;
    RaceFrame result = a;
    result.fraction = t;
    result.nextObjectClock = b.objectClock;
    // A relocated kart, and the player's view with it, holds the earlier tick instead of
    // sweeping across the course.
    if (!b.racers.front().relocated) result.view = course::inBetween(a.view, b.view, t);
    result.animationTick = std::lerp(a.animationTick, b.animationTick, t);
    result.fadeAlpha = unsigned(std::lround(std::lerp(float(a.fadeAlpha), float(b.fadeAlpha), t)));
    for (unsigned i = 0; i < a.racerCount; ++i)
        if (!b.racers[i].relocated) interpolate(result.racers[i], b.racers[i], t);
    // Item objects blend with their next position. Ones that are gone by then keep theirs.
    for (auto& object : result.items.objects) {
        const auto next = std::ranges::find(b.items.objects, object.id, &ItemObjectView::id);
        if (next != b.items.objects.end()) object = inBetween(object, *next, t);
    }
    // Traffic blends toward the same vehicle's next pose. One hidden in either update keeps this
    // update's pose.
    for (auto& vehicle : result.traffic) {
        const auto next = std::ranges::find(b.traffic, vehicle.row, &TrafficView::row);
        if (next == b.traffic.end() || !vehicle.visible || !next->visible) continue;
        vehicle.position = vector(blend(point(vehicle.position), point(next->position), t));
        const Vec3 forward = normalized(vector(blend(point(vehicle.forward), point(next->forward), t)));
        const Vec3 up = normalized(vector(blend(point(vehicle.up), point(next->up), t)));
        if (length(forward) > 0 && length(up) > 0) vehicle.forward = forward, vehicle.up = up;
        vehicle.scale = vector(blend(point(vehicle.scale), point(next->scale), t));
    }
    // Bridge tilt is continuous over its whole cycle.
    for (unsigned i = 0; i < std::min(a.bridgeCount, b.bridgeCount); ++i) {
        auto& pose = result.bridges[i];
        const auto& next = b.bridges[i];
        pose.tilt = std::lerp(pose.tilt, next.tilt, t);
        pose.frame = std::lerp(pose.frame, next.frame, t);
        pose.radians = blend(pose.radians, next.radians, t);
    }
    // Moving item boxes blend toward the next update unless their route restarted there.
    for (std::size_t i = 0; i < std::min(a.items.boxes.size(), b.items.boxes.size()); ++i) {
        auto& box = result.items.boxes[i];
        const auto& next = b.items.boxes[i];
        if (!next.jumped && (box.center.x != next.center.x || box.center.y != next.center.y || box.center.z != next.center.z))
            box.center = vector(blend(point(box.center), point(next.center), t));
    }
    return result;
}

float steering(Input input, bool mirror) {
    const float stick =
        input.left || input.right ? float(input.right) - float(input.left) : std::clamp(input.x, -1.f, 1.f);
    return mirror ? -stick : stick;
}

// The GameCube handler (0x805201B0) takes a trick from a fresh directional press, choosing Up,
// Down, Right, then Left. Up and Down also come from the movement controls, which do not steer.
// Sideways tricks come only from the trick controls so steering never starts one.
std::uint8_t trickPress(Input now, Input before, bool mirror) {
    const auto fresh = [&](bool Input::*a, bool Input::*b) { return (now.*a || now.*b) && !(before.*a || before.*b); };
    std::uint8_t direction = 0;
    if (fresh(&Input::up, &Input::trickUp))
        direction = 1;
    else if (fresh(&Input::down, &Input::trickDown))
        direction = 2;
    else if (now.trickRight && !before.trickRight)
        direction = 4;
    else if (now.trickLeft && !before.trickLeft)
        direction = 3;
    return course::Trick::mirrored(direction, mirror);
}

}  // namespace

struct RaceScene::Impl {
    const Selection selection;
    const bool retro;
    const course::CourseAssets assets;
    const CourseRoute route;
    const course::ObjectConditions conditions;
    course::CoursePhysics physics;
    const CannonCourse cannons;
    const course::WaterCourse currents;
    const unsigned racers;
    const rider::Grid grid;
    // A battle round: each entrant's numbered start, the arena side of the round (CPU steering,
    // eliminations, coins and scores, and the round's random stream) and the CPUs' item handlers.
    const std::array<unsigned, battle::entrants> spawns;
    std::optional<battle::Arena> arena;
    std::array<cpu::ItemControl, 12> battleItems{};
    // Grand Prix opponents and the race's random stream. Time Trials and battles have neither.
    std::optional<CpuField> cpus;
    // The recording and the racer it drives: the ghost in a challenge, the player's kart when watching.
    std::optional<trial::GhostInput> ghost;
    unsigned ghostRacer{};
    RaceItems items;
    // Cars, trucks and bomb cars on the course's object routes, moved by each object update.
    Traffic traffic;
    // Time Trials have no boxes, so no roulette ever draws from this.
    cpu::Random idleRandom{};
    course::Camera camera;
    course::CourseRenderer renderer;
    std::vector<Entrant> field;
    Timing timing;
    Layers layers;
    Layers::Draw prepare;
    std::array<RaceFrame, 3> frames{};
    // The bumps of this tick's kart update, for the thunder cloud.
    std::vector<KartContact> contacts;
    // The player's controls from the first recorded grid tick through the finish.
    std::vector<trial::RecordedInput> recorded;
    // Gates whose music flags the player has already reported in this race.
    std::vector<bool> musicGates = std::vector<bool>(route.checkpointMusic.size());
    unsigned index{};
    bool initialized{}, gridReady{}, skipped{};
    Input held{};  // the previous tick's controls, for trick press edges
    std::uint8_t trick{};

    Impl(const Path& files, const Path& mod, Selection selected)
        : selection(selected),
          retro(!mod.empty()),
          assets(loadAssets(files, mod, selection)),
          route(readRoute(assets.kmp())),
          conditions(route, assets.members),
          physics(assets.kcl(),
                  course::loadCourseObjects(assets, route, retro,
                                            {roundClass(selection, retro, route.stage.speedFactor).engine,
                                             assets.courseId})),
          cannons(route, courseFile(assets, "course.lex"), retro,
                  roundClass(selection, retro, route.stage.speedFactor).cc),
          currents(route, assets.courseId),
          racers(racerCount(selection)),
          grid(selection.trial != Trial::none ? trialGrid(selection)
               : selection.previousGrid
                   ? *selection.previousGrid
                   : rider::grandPrixGrid(
                         selection.driver, selection.vehicle, selection.engineClass, mod,
                         {.mixedVehicles = selection.mixedVehicles,
                          .vehicles = selection.cpuVehicles,
                          .playerVariant = selection.costume,
                          .seeds = {}})),
          spawns([&] {
              cpu::Random draw{selection.seed};
              return battle::shuffledSpawns(draw);
          }()),
          items(route, assets.common.at(retro ? "ItemSlotRR.bin" : "ItemSlot.bin"), courseFile(assets, "ObjFlow.bin"),
                retro, itemRules(selection), assets.common.at("kartParam.bin"), commonFile(assets, "driver.brres")),
          traffic(route, courseFile(assets, "ObjFlow.bin"), commonFile(assets, "GeoHitTableKart.bin"),
                  commonFile(assets, "GeoHitTableKartObj.bin"),
                  {.timeTrial = selection.trial != Trial::none,
                   .manager = Traffic::highwayManager(retro, assets.courseId, assets.find("K_car_body.brres"),
                                                      assets.find("K_truck.brres"))},
                  &physics),
          // The grid pan follows the player's own slot, in a battle its numbered start. Time Trial
          // racers all share slot zero.
          camera(selection.battle != Battle::none
                     ? course::Camera(assets.kmp(), assets.common, selection.vehicle, 832.f / 456, startOf(0))
                     : course::Camera(assets.kmp(), assets.common, selection.vehicle, 832.f / 456, grid[0].gridSlot,
                                      selection.trial == Trial::none ? 12u : 1u)),
          renderer(assets) {
        // Retro Rewind's transmission (803D2AF0, 803D2A24): the menu choice for the player, a
        // recording's own mode for its racer, and none for CPUs. PAL keeps every vehicle's own.
        // CPUs drift manually with hops and mini-turbos (KartState +4 bit 3), whatever the
        // player chose.
        const unsigned chosen = retro ? selection.transmission : 0;
        const course::RetroHandling handling{.ultraMiniTurbo = course::ultraMiniTurbos(mod),
                                             .brakeDrift = selection.brakeDrift};
        field.reserve(racers);
        if (selection.battle != Battle::none) {
            // Battle entrants stand at their numbered starts and fall for 190 updates.
            const auto game = selection.battle == Battle::coin ? battle::Game::coin : battle::Game::balloon;
            battle::Setup setup{.game = game, .spawns = spawns, .seed = selection.seed + 1};
            if (selection.teams)
                for (unsigned i = 0; i < setup.teams.size(); ++i) setup.teams[i] = battle::alternateTeam(i);
            arena.emplace(route, courseFile(assets, "ObjFlow.bin"), battle::loadRules(assets, game, retro), setup);
            for (unsigned i = 0; i < grid.size(); ++i) {
                field.emplace_back(assets, route, physics, grid[i], selection, retro, handling, startOf(i),
                                   !i && selection.automatic, i ? 0 : chosen, i);
                field.back().driver.useBattleFalls();
            }
        } else if (selection.trial == Trial::none) {
            cpus.emplace(route, assets, selection, grid, retro);
            for (unsigned i = 0; i < grid.size(); ++i)
                field.emplace_back(assets, route, physics, grid[i], selection, retro, handling, gridSlot(i, 12),
                                   !i && selection.automatic, i ? 0 : chosen, i);
        } else {
            if (selection.trial != Trial::solo) {
                if (selection.recording)
                    ghost.emplace(selection.recording);
                else
                    ghost.emplace(selection.ghost);
                ghostRacer = selection.trial == Trial::challenge ? 1 : 0;
            }
            // A recording drives with its own controls and transmission, also on Retry and Watch Replay.
            const bool recordedAutomatic = ghost && ghost->automaticDrift();
            const unsigned recorded = ghost && retro ? ghost->transmission() : 0;
            if (selection.trial == Trial::watch)
                field.emplace_back(assets, route, physics, grid[0], selection, retro, handling, gridSlot(0, 1),
                                   recordedAutomatic, recorded, 0);
            else
                field.emplace_back(assets, route, physics, grid[0], selection, retro, handling, gridSlot(0, 1),
                                   selection.automatic, chosen, 0);
            if (selection.trial == Trial::challenge)
                field.emplace_back(assets, route, physics, grid[1], selection, retro, handling, gridSlot(1, 1),
                                   recordedAutomatic, recorded, 1);
        }
        // 118 boxes test the course as a stationary sphere would, before any update. One whose
        // deepest floor is a moving drivable object's keeps its place in that object's collision
        // frame, which the object update moves once per simulated update. On slot 0x24 it keeps
        // its landing x and z (8082945C).
        items.settleBoxes([this](Vec3 center, float radius) -> std::optional<Landing> {
            constexpr std::uint32_t mask = 0x6cebdfff;
            const float inf = std::numeric_limits<float>::infinity();
            const auto hit = physics.sphere(point(center), {inf, inf, inf}, radius, mask);
            if (!hit) return std::nullopt;
            Landing landing{vector(hit.displacement), {}};
            if (const auto support = hit.support) {
                const auto landed = physics.supportFrame(*support);
                landing.carry = [this, support = *support, landed](Vec3 p) {
                    return vector(physics.supportFrame(support).toCourse(landed.toLocal(point(p))));
                };
            }
            return landing;
        }, assets.courseId == 0x24);
        for (auto& racer : field) {
            racer.driver.useCannons(cannons);
            racer.driver.useWater(currents);
            racer.driver.useFallAreas(route, retro);
        }
        items.useCourse(physics);
        items.usePaths(course::PathGroups(route, assets.members));
        installLayers(files, mod);
        // Time Trials have no flyover. The grid starts with the race section. Battle stage groups
        // are not cups.
        timing.begin(selection.trial == Trial::none ? camera.openingDuration() : 0,
                     port::cup::gridGap(retro, arena ? -1 : int(selection.cup)));
        // The cup menu already presented two delayed frames. Submit the two
        // initial neutral updates so new input still affects display tick +2.
        submit(0, {});
        timing.step(false);
        submit(1, {});
    }

    course::GridSlot gridSlot(unsigned racer, unsigned count) const {
        return course::startingGrid(assets.kmp(), grid[racer].gridSlot, count);
    }

    // A battle entrant's numbered start.
    course::GridSlot startOf(unsigned racer) const {
        const auto& start = battle::arenaStart(route, spawns[racer]);
        return {point(start.position), point(start.rotation)};
    }

    void installLayers(const Path& files, const Path& mod) {
        auto objects = std::make_shared<ObjectRenderer>(files, mod, assets, selection, grid);
        auto racers = std::make_shared<RacerRenderer>(files, mod, assets, selection, grid);
        layers.objects = [objects](const RaceFrame& frame) { objects->draw(frame); };
        auto hud = std::make_shared<Hud>(files, mod, assets, selection);
        layers.hud = [hud](const RaceFrame& frame) { hud->draw(frame); };
        layers.racers = [racers, objects](const RaceFrame& frame) {
            racers->draw(frame);
            objects->drawItemEffects(frame);
        };
        prepare = [objects, racers, hud](const RaceFrame& frame) {
            objects->update(frame);
            racers->update(frame);
            hud->update(frame);
        };
    }

    void submit(unsigned slot, Input input) {
        // Present tick N only after both animation samples N and N+1 exist.
        frames[slot] = simulate(input);
        prepare(frames[slot]);
    }

    void beginGrid() {
        for (auto& racer : field) racer.reset();
        camera.beginGrid(field.front().cameraPlayer());
        gridReady = true;
    }

    // PlayerSub10_doRespawn (0x80584334) at the JGPT marker of the last checkpoint with one. The
    // lap tracker relocates without counting a crossing. A malformed course without that marker
    // leaves the kart falling.
    bool relocate(unsigned racer) {
        auto& entrant = field[racer];
        const int marker = entrant.laps.respawn();
        if (marker < 0 || std::size_t(marker) >= route.respawns.size()) return false;
        const auto& jgpt = route.respawns[std::size_t(marker)];
        // Time Trial entrants take the marker itself (spawn at 0x8051896C), Grand Prix ones their lane.
        const auto position =
            course::respawnPosition(point(jgpt.position), point(jgpt.rotation), racer, selection.trial != Trial::none);
        entrant.driver.relocate(position, jgpt.rotation.y);
        items.respawn(racer);
        entrant.laps.relocate(vector(position));
        if (racer && !layers.cpu && cpus) cpus->respawn(racer - 1, jgpt, vector(position));
        return true;
    }

    // Boxes test the poses this tick started from, and draws share the race stream with the CPUs.
    // Empty grid slots, finishers, karts in a cannon and falling or lowering karts neither take
    // boxes nor use items. A mushroom boosts from the next tick.
    // A battle's eliminated and reviving karts are out of the item world too.
    bool itemActive(unsigned racer, const RaceFrame& start, unsigned finishMs) const {
        const auto& driver = field[racer].driver;
        const auto rescue = driver.rescue();
        const bool falling = rescue == course::Driver::Rescue::falling || rescue == course::Driver::Rescue::lowering;
        const bool out = arena && arena->ghosted(racer);
        return !finishMs && start.racers[racer].state.cannon < 0 && !driver.inCannon() && !falling && !out;
    }

    // Karts no thunder cloud stays with or moves to: in a cannon, lowered after a fall or landing,
    // or out of a battle. A kart still falling keeps its cloud.
    bool cloudless(unsigned racer, const RaceFrame& start) const {
        const auto& driver = field[racer].driver;
        const auto rescue = driver.rescue();
        return start.racers[racer].state.cannon >= 0 || driver.inCannon() ||
               rescue == course::Driver::Rescue::lowering || rescue == course::Driver::Rescue::landing ||
               (arena && arena->ghosted(racer));
    }

    // Each holder as the previous item step left it: the inventory, a running roulette and the
    // objects still out on the kart.
    cpu::ItemHolderView holder(unsigned racer, const RaceFrame& previous) const {
        const auto out = items.equipped(racer);
        return {items.held(racer).item, items.roulette(racer).spinning, out.item, out.count,
                itemActive(racer, previous, previous.racers[racer].finishMs)};
    }

    // A battle CPU's item handler (0x807333C8) after its arena route update, ranked by the round.
    ItemControl battleItem(unsigned racer, const RaceFrame& previous) {
        const std::array<unsigned, 1> humans{previous.racers[0].place};
        const cpu::ItemSituation situation{.place = previous.racers[racer].place,
                                           .racers = racers,
                                           .humans = humans,
                                           .cpuMode = selection.cpuMode.value_or(1)};
        return battleItems[racer].update(holder(racer, previous), situation, arena->random()).control();
    }

    // Each racer as the traffic checks see it: the hull this update started from at the kart's
    // size, and where this update left the kart, standing in for the dynamics position the
    // original reads within the update. A bullet's hit table column goes before a star's and a
    // star's before a mega's, as in the rams.
    std::vector<TrafficRacer> trafficRacers(unsigned active, std::span<const course::Transform3, 12> startPoses) const {
        std::vector<TrafficRacer> list(racers);
        for (unsigned i = 0; i < racers; ++i) {
            const auto status = items.moved(i);
            const auto& driver = field[i].driver;
            list[i] = {.pose = startPoses[i],
                       .vehicle = grid[i].vehicleId,
                       .scale = items.movedSize(i),
                       .position = vector(driver.state().position),
                       .radius = driver.radius(),
                       .up = vector(driver.smoothedUpAxis()),
                       .column = status.bullet ? 3u : status.star ? 1u : status.mega ? 2u : 0u,
                       .active = bool(active >> i & 1)};
        }
        return list;
    }

    void stepItems(RaceFrame& result, std::span<const ItemControl, 12> controls,
                   std::span<const course::Transform3, 12> startPoses) {
        const auto& start = frames[(index + 1) % frames.size()];
        unsigned active = 0;
        KartTick karts{contacts};
        for (unsigned i = 0; i < racers; ++i) {
            if (itemActive(i, start, result.racers[i].finishMs)) active |= 1u << i;
            if (cloudless(i, start)) karts.cloudless |= 1u << i;
        }
        // The kart object checks of this update (0x8082AB04), once every kart has moved. The
        // traffic reacts to the racers the items count as active.
        std::vector<TrafficHit> hits;
        if (timing.racing()) hits = traffic.contacts(trafficRacers(active, startPoses), result.presence);
        karts.traffic = hits;
        auto& random = arena ? arena->random() : cpus ? cpus->random() : idleRandom;
        const unsigned used = items.step(start, active, controls, random, timing.racing(), result.presence, karts);
        for (unsigned i = 0; i < racers; ++i) {
            if (used >> i & 1) field[i].driver.itemBoost(RaceItems::mushroomFrames);
            field[i].driver.setItems(items.drive(i));
            result.racers[i].damaged = items.drive(i).action.locked;
        }
        result.items = items.view();
        // A vanishing battle kart shrinks away.
        if (arena)
            for (unsigned i = 0; i < racers; ++i) result.items.status[i].scale *= arena->scale(i);
    }

    // The round after this update's hits: ranks, item rows, the view and the clock.
    void battleStatus(RaceFrame& result) {
        const auto& round = *arena;
        const auto& score = round.score();
        const bool racing = timing.racing();
        auto& view = result.battle;
        view.game = selection.battle;
        view.teams = score.teams();
        view.teamPoints = score.result().teamPoints;
        for (unsigned i = 0; i < racers; ++i) {
            const auto& entrant = score.at(i);
            view.racers[i] = {entrant.score, entrant.balloons, entrant.coins, entrant.rank, std::uint8_t(entrant.team),
                              round.out(i) != battle::Out::none, round.ghosted(i)};
            result.racers[i].place = entrant.rank;
            result.racers[i].itemRow = score.itemRow(i);
        }
        for (const auto& coin : round.coins()) view.coins.push_back(coin.position);
        auto& status = result.status;
        status.remainingMs = racing ? round.clock().remainingMs() : round.clock().limitMs;
        status.timeUp = racing && round.clock().expired();
        status.scoresFinal = racing && round.finished();
        status.laps = 0;
        if (status.timeUp) status.phase = Phase::finish;
    }

    RaceFrame simulate(Input input) {
        RaceFrame result{};
        result.racerCount = racers;
        auto& status = result.status;
        status.tick = timing.frame;
        status.gridTick = unsigned(std::max(0, timing.gridTick()));
        result.fadeAlpha = timing.fadeAlpha();
        result.animationTick = float((timing.opening() ? timing.frame : status.gridTick) + 2);
        result.shot = camera.shotIndex();
        result.items = items.view();
        status.phase = timing.opening()     ? Phase::flyover
                       : timing.racing()    ? Phase::racing
                       : timing.countdown() ? Phase::countdown
                                            : Phase::grid;
        if (!gridReady && (!timing.opening() || !timing.update())) beginGrid();
        if (!timing.update()) {
            // The gap is opaque. Keep the preceding pose without stepping physics.
            const auto& previous = frames[(index + 1) % frames.size()];
            result.view = previous.view;
            result.racers = previous.racers;
            result.bridges = previous.bridges;
            result.bridgeCount = previous.bridgeCount;
            result.traffic = previous.traffic;
            result.objectClock = result.nextObjectClock = previous.objectClock;
            result.presence = previous.presence;
            result.battle = previous.battle;
            status.laps = previous.status.laps;
            status.remainingMs = previous.status.remainingMs;
            // No item step ran, so no roulette updated.
            result.items.roulettes = {};
            return result;
        }
        if (timing.countdown()) status.countdown = Timing::raceStart - status.gridTick;
        // Objects update once per simulated tick, before any kart. The race manager's timer starts
        // with the countdown, so GO (grid tick 411) is 240.
        auto clock = physics.clock();
        ++clock.updates;
        clock.raceTimer = std::max(0, timing.gridTick() - int(Timing::countdownStart));
        physics.advance(clock);
        traffic.advance();
        result.objectClock = result.nextObjectClock = clock;
        // Conditional objects follow each racer's standing as RaceInfo left it before this object
        // update, before any respawn below. The broad search follows the local screen's racer in a
        // race and every human and ghost in a Time Trial. The camera follows racer 0.
        std::array<course::RaceStanding, 12> standings{};
        for (unsigned i = 0; i < racers; ++i) standings[i] = field[i].standing();
        const unsigned viewers = selection.trial == Trial::none ? 1u : (1u << racers) - 1;
        result.presence = conditions.presence(std::span(standings).first(racers), viewers, 0);
        physics.setPresence(result.presence);
        // Drawing reads this copy, never the physics.
        const auto poses = physics.bridgePoses();
        result.bridgeCount = unsigned(std::min(poses.size(), result.bridges.size()));
        std::copy_n(poses.begin(), result.bridgeCount, result.bridges.begin());
        // A fall counts down before the AI update, which may start a forced rescue of its own.
        std::array<bool, 12> due{};
        if (timing.racing() && !arena)
            for (unsigned i = 0; i < racers; ++i) due[i] = field[i].driver.fallExpired();
        // Integrate every chassis before resolving contacts between karts.
        std::array<course::DriverInput, 12> inputs{};
        std::array<course::Driver*, 12> drivers{};
        // The player's item control is L, aimed with the stick. A recording presses its own
        // racer's item button.
        std::array<ItemControl, 12> itemControls{};
        itemControls[0].button = input.costumePrev && !(ghost && ghostRacer == 0);
        itemControls[0].stickY = input.up ? 1.f : input.down ? -1.f : std::clamp(input.y, -1.f, 1.f);
        for (unsigned i = 0; i < racers; ++i) {
            drivers[i] = &field[i].driver;
            drivers[i]->setProgress(std::uint16_t(field[i].laps.checkpoint()), field[i].laps.currentKey());
            auto& racer = result.racers[i];
            racer.entry = grid[i];
            racer.place = grid[i].gridSlot + 1;
            auto& controls = inputs[i];
            if (timing.racing() || timing.countdown()) {
                if (ghost && i == ghostRacer) {
                    // The ghost pad (0x80520B9C) replays the recorded direction on every tick,
                    // mirrored like the player's.
                    controls = ghost->at(status.gridTick, timing.racing(), selection.mirror && !retro);
                    if (ghost->item(status.gridTick)) itemControls[i].button = true;
                } else if (i == 0 && selection.trial != Trial::none && status.gridTick < trial::firstInputTick) {
                    // A Time Trial reads the player from the first recorded input, as a recording does.
                    itemControls[0] = {};
                } else if (i == 0) {
                    controls.accelerate = input.confirm;
                    controls.brake = input.back || input.brake;
                    controls.drift = input.drift || input.costumeNext;
                    controls.brakeDrift = controls.accelerate && controls.brake && controls.drift;
                    controls.steering = steering(input, selection.mirror && !retro);
                    controls.wheel = retro;
                    controls.trick = trick;
                    // Only the analog stick tilts the nose. The D-pad's up and down are tricks.
                    controls.vertical = input.y;
                } else if (layers.cpu && cpus) {
                    controls = layers.cpu(i, field[i].driver.state(), status.gridTick);
                } else if (cpus && timing.countdown()) {
                    controls.accelerate = cpus->throttle(i - 1, status.gridTick);
                }
            }
            controls.racing = timing.racing();
        }
        if (arena && timing.racing()) {
            // The arena moves the falls, eliminations and CPU steering of this update, then each
            // CPU's item handler reads the holder the last item step left.
            arena->begin(std::span(drivers).first(racers), std::span(inputs).first(racers), 1u);
            // From the update the stage ends on, no item or ram starts a damage reaction.
            if (arena->finished()) items.endBattleStage();
            const auto& previous = frames[(index + 1) % frames.size()];
            for (unsigned i = 0; i < racers; ++i) {
                inputs[i].racing = true;
                if (i) itemControls[i] = battleItem(i, previous);
                result.racers[i].relocated = arena->relocated(i);
                if (arena->relocated(i)) items.respawn(i);
            }
        }
        if (!layers.cpu && cpus && timing.racing()) {
            // Offline opponents read the previous logical frame before this tick's physics.
            std::span<course::DriverInput, CpuField::count> opponents(inputs.data() + 1, CpuField::count);
            const auto& previous = frames[(index + 1) % frames.size()];
            std::array<cpu::ItemHolderView, 12> holders{};
            // Each holder as the previous item step left it: the inventory, a running roulette and
            // the objects still out on the kart.
            for (unsigned i = 0; i < racers; ++i) holders[i] = holder(i, previous);
            cpus->advance(previous, status.gridTick, opponents, holders);
            for (unsigned i = 0; i < CpuField::count; ++i) {
                if (cpus->opponent(i).rescue) field[i + 1].driver.startFall();
                itemControls[i + 1] = cpus->opponent(i).item.control();
            }
        }
        // The respawn function runs in the kart update, after every AI update of the tick.
        if (!arena)
            for (unsigned i = 0; i < racers; ++i) result.racers[i].relocated = due[i] && relocate(i);
        std::array<course::Transform3, 12> startPoses{};
        for (unsigned i = 0; i < racers; ++i) startPoses[i] = field[i].driver.pose();
        contacts.clear();
        if (arena || (cpus && (layers.cpu || cpus->hasRoute()))) {
            course::Driver::advanceAll(drivers, inputs, &contacts);
        } else {
            // Stationary slots and Time Trial ghosts do not block the circuit.
            for (unsigned i = 0; i < racers; ++i) drivers[i]->advance(inputs[i]);
        }
        // Keep what drove the player for a replay, through the update that finishes.
        const bool live = selection.trial != Trial::none && !(ghost && ghostRacer == 0);
        if (live && status.gridTick >= trial::firstInputTick && !field.front().laps.finished())
            recorded.push_back({inputs[0], itemControls[0].button});
        if (arena && timing.racing()) arena->moved(std::span(drivers).first(racers));
        for (unsigned i = 0; i < racers; ++i) field[i].updatePose(result.racers[i], inputs[i], !arena);
        stepItems(result, itemControls, startPoses);
        // Drawing reads this copy, taken once the kart checks of this update could have knocked
        // or burst a vehicle.
        result.traffic = traffic.view();
        if (arena) {
            // Only this update's hits score, once, and the ranks follow every change of it.
            if (timing.racing()) arena->applyItemHits(result.items.hits);
            arena->rerank();
            battleStatus(result);
        }
        if (cpus && !timing.opening()) cpus->finishUpdate();
        const auto& local = field.front();
        auto player = local.cameraPlayer();
        if (!local.driver.automaticDrift()) player.driftDirection = local.driver.driftDirection();
        result.view = camera.advance(player);
        // Time Trials have no rank. Every entrant keeps place 1 from its grid slot.
        if (timing.racing() && selection.trial == Trial::none && !arena) {
            std::array<unsigned, 12> order{};
            std::iota(order.begin(), order.end(), 0u);
            std::sort(order.begin(), order.end(), [&](unsigned x, unsigned y) {
                return result.racers[x].aheadOf(result.racers[y]);
            });
            for (unsigned i = 0; i < order.size(); ++i) result.racers[order[i]].place = i + 1;
        }
        if (timing.racing()) {
            status.elapsed = status.gridTick - Timing::raceStart + 1;
        }
        status.place = result.racers.front().place;
        status.speed = local.driver.state().speed;
        if (arena) return result;
        status.elapsedMs = unsigned(local.laps.elapsedMs());
        status.wrongWay = local.laps.wrongWay();
        status.lap = unsigned(local.laps.lap());
        status.laps = unsigned(local.laps.totalLaps());
        status.checkpoint = local.laps.checkpoint();
        if (const int gate = local.laps.entered(); retro && gate >= 0 && unsigned(gate) < musicGates.size() &&
                                                   !musicGates[unsigned(gate)]) {
            musicGates[unsigned(gate)] = true;
            status.musicFlags = route.checkpointMusic[unsigned(gate)];
        }
        const int lastLap = local.laps.finished() ? local.laps.lap() : local.laps.lap() - 1;
        status.lastLapMs = unsigned(local.laps.lapTimeMs(lastLap));
        if (local.laps.finished()) status.phase = Phase::finish;
        return result;
    }

    void advance(Input input) {
        trick = trickPress(input, held, selection.mirror && !retro);
        held = input;
        if (initialized) index = (index + 1) % frames.size();
        initialized = true;
        skipped = timing.step(input.confirm);
        submit((index + 2) % frames.size(), input);
        if (layers.audio) layers.audio(frames[(index + 2) % frames.size()]);
        if (layers.update) layers.update(frames[index]);
    }

    Bytes draw(const RaceFrame& frame) {
        auto world = [&] {
            if (layers.objects) layers.objects(frame);
            if (layers.racers) layers.racers(frame);
            if (layers.postProcess) layers.postProcess(frame);
        };
        auto hud = [&] {
            if (layers.hud) layers.hud(frame);
        };
        return renderer.compose(frame.view, frame.animationTick, world, hud, frame.fadeAlpha,
                                selection.mirror && !retro);
    }
};

RaceScene::RaceScene(const Path& files, const Path& mod, Selection selection)
    : impl(std::make_unique<Impl>(files, mod, selection)) {}
RaceScene::~RaceScene() = default;
void RaceScene::advance(Input input) { impl->advance(input); }
void RaceScene::hold(Input input) { impl->held = input; }
Bytes RaceScene::render(float fraction) {
    if (!(fraction >= 0 && fraction <= 1)) throw std::invalid_argument("Invalid race subframe fraction");
    if (fraction == 0) return impl->draw(frame());
    const auto& next = impl->frames[(impl->index + 1) % impl->frames.size()];
    return impl->draw(fraction == 1 ? next : between(frame(), next, fraction));
}
const Status& RaceScene::status() const { return frame().status; }
const Status& RaceScene::logicalStatus() const { return logicalFrame().status; }
const RaceFrame& RaceScene::logicalFrame() const { return impl->frames[(impl->index + 2) % impl->frames.size()]; }
const RaceFrame& RaceScene::frame() const { return impl->frames[impl->index]; }
const course::CourseAssets& RaceScene::assets() const { return impl->assets; }
Layers& RaceScene::layers() { return impl->layers; }
bool RaceScene::skippedIntro() const { return impl->skipped; }
bool RaceScene::introEnding() const { return !impl->skipped && impl->timing.fadesNext(); }
bool RaceScene::finished() const { return status().phase == Phase::finish; }
const std::vector<trial::RecordedInput>& RaceScene::playerInputs() const { return impl->recorded; }
battle::RoundResult RaceScene::battleResult() const {
    if (!impl->arena) throw std::logic_error("Not a battle round");
    return impl->arena->score().result();
}
std::vector<unsigned> RaceScene::lapTimesMs() const {
    const auto& laps = impl->field.front().laps;
    std::vector<unsigned> times;
    const int completed = laps.finished() ? laps.lap() : laps.lap() - 1;
    for (int lap = 1; lap <= completed; ++lap) times.push_back(unsigned(laps.lapTimeMs(lap)));
    return times;
}

}  // namespace native::race
