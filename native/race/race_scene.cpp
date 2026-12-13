#include "race_scene.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>
#include <stdexcept>
#include <string>
#include <utility>

#include "cannon.hpp"
#include "course_assets.hpp"
#include "course_objects.hpp"
#include "course_renderer.hpp"
#include "cpu_field.hpp"
#include "driver.hpp"
#include "engine_class.hpp"
#include "hud.hpp"
#include "laps.hpp"
#include "logic/cup_logic.hpp"
#include "object_renderer.hpp"
#include "race_frame.hpp"
#include "racer_renderer.hpp"
#include "race_timing.hpp"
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

struct Entrant {
    course::GridSlot start;
    course::Driver driver;
    LapTracker laps;

    Entrant(const course::CourseAssets& assets, const CourseRoute& route, const course::CoursePhysics& physics,
            const rider::GridEntry& entry, const Selection& selection, bool retro, unsigned count, bool automatic,
            unsigned transmission)
        : start(course::startingGrid(assets.kmp(), entry.gridSlot, count)),
          driver(physics,
                 course::KartGeometry(assets.common.at(std::string(course::vehicleBsp(entry.vehicleId))),
                                      assets.common.at("bikePartsDispParam.bin"), entry.vehicleId,
                                      assets.common.at("kartParam.bin")),
                 course::DriverStats(assets.common.at("kartParam.bin"), assets.common.at("driverParam.bin"),
                                     entry.vehicleId, entry.driverId,
                                     engineClass(selection, retro, route.stage.speedFactor).speed,
                                     transmission, automatic, retro),
                 start.position, start.rotation),
          laps(route, retro) {
        laps.reset(vector(driver.state().position));
    }

    void reset() {
        driver.reset(start.position, start.rotation);
        laps.reset(vector(driver.state().position));
    }

    void updatePose(RacerPose& racer, course::DriverInput input) {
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
        // A falling kart keeps its sector until relocation, without counting what it falls past.
        if (input.racing && driver.rescue() == course::Driver::Rescue::falling)
            laps.hold();
        else if (input.racing)
            laps.update(vector(racer.state.position), vector(racer.state.direction));
        racer.progress = laps.completion();
        racer.lap = unsigned(laps.lap());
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

// Time Trials turn the boxes off and start every entrant with three mushrooms.
ItemRules itemRules(const Selection& selection) {
    if (selection.trial == Trial::none) return {};
    return {.boxes = false, .tripleMushrooms = (1u << racerCount(selection)) - 1};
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
    // Bridge tilt is continuous over its whole cycle.
    for (unsigned i = 0; i < std::min(a.bridgeCount, b.bridgeCount); ++i) {
        auto& pose = result.bridges[i];
        const auto& next = b.bridges[i];
        pose.tilt = std::lerp(pose.tilt, next.tilt, t);
        pose.frame = std::lerp(pose.frame, next.frame, t);
        pose.radians = blend(pose.radians, next.radians, t);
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
    course::CoursePhysics physics;
    const CannonCourse cannons;
    const unsigned racers;
    const rider::Grid grid;
    // Grand Prix opponents and the race's random stream. Time Trials have neither.
    std::optional<CpuField> cpus;
    // The recording and the racer it drives: the ghost in a challenge, the player's kart when watching.
    std::optional<trial::GhostInput> ghost;
    unsigned ghostRacer{};
    RaceItems items;
    // Time Trials have no boxes, so no roulette ever draws from this.
    cpu::Random idleRandom{};
    course::Camera camera;
    course::CourseRenderer renderer;
    std::vector<Entrant> field;
    Timing timing;
    Layers layers;
    Layers::Draw prepare;
    std::array<RaceFrame, 3> frames{};
    // The player's controls from the first recorded grid tick through the finish.
    std::vector<trial::RecordedInput> recorded;
    unsigned index{};
    bool initialized{}, gridReady{}, skipped{};
    Input held{};  // the previous tick's controls, for trick press edges
    std::uint8_t trick{};

    Impl(const Path& files, const Path& mod, Selection selected)
        : selection(selected),
          retro(!mod.empty()),
          assets(course::loadGrandPrix(files, mod, selection.cup, selection.race, selection.variant)),
          route(readRoute(assets.kmp())),
          physics(assets.kcl(), course::loadCourseObjects(assets, route)),
          cannons(route, courseFile(assets, "course.lex"), retro,
                  engineClass(selection, retro, route.stage.speedFactor).cc),
          racers(racerCount(selection)),
          grid(selection.trial != Trial::none ? trialGrid(selection)
               : selection.previousGrid
                   ? *selection.previousGrid
                   : rider::grandPrixGrid(
                         selection.driver, selection.vehicle, selection.engineClass, mod,
                         {.mixedVehicles = selection.mixedVehicles, .playerVariant = selection.costume, .seeds = {}})),
          items(route, assets.common.at(retro ? "ItemSlotRR.bin" : "ItemSlot.bin"), courseFile(assets, "ObjFlow.bin"),
                retro, itemRules(selection)),
          // The grid pan follows the player's own slot. Time Trial racers all share slot zero.
          camera(assets.kmp(), assets.common, selection.vehicle, 832.f / 456, grid[0].gridSlot,
                 selection.trial == Trial::none ? 12u : 1u),
          renderer(assets) {
        // Retro Rewind's transmission (803D2AF0, 803D2A24): the menu choice for the player, a
        // recording's own mode for its racer, and none for CPUs. PAL keeps every vehicle's own.
        const unsigned chosen = retro ? selection.transmission : 0;
        field.reserve(racers);
        if (selection.trial == Trial::none) {
            cpus.emplace(route, assets, selection, grid, retro);
            for (unsigned i = 0; i < grid.size(); ++i)
                field.emplace_back(assets, route, physics, grid[i], selection, retro, 12u, i || selection.automatic,
                                   i ? 0 : chosen);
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
                field.emplace_back(assets, route, physics, grid[0], selection, retro, 1u, recordedAutomatic, recorded);
            else
                field.emplace_back(assets, route, physics, grid[0], selection, retro, 1u, selection.automatic, chosen);
            if (selection.trial == Trial::challenge)
                field.emplace_back(assets, route, physics, grid[1], selection, retro, 1u, recordedAutomatic, recorded);
        }
        for (auto& racer : field) racer.driver.useCannons(cannons);
        installLayers(files, mod);
        // Time Trials have no flyover. The grid starts with the race section.
        timing.begin(selection.trial == Trial::none ? camera.openingDuration() : 0,
                     port::cup::gridGap(retro, int(selection.cup)));
        // The cup menu already presented two delayed frames. Submit the two
        // initial neutral updates so new input still affects display tick +2.
        submit(0, {});
        timing.step(false);
        submit(1, {});
    }

    void installLayers(const Path& files, const Path& mod) {
        auto objects = std::make_shared<ObjectRenderer>(files, mod, assets, selection, grid);
        auto racers = std::make_shared<RacerRenderer>(files, mod, assets, selection, grid);
        layers.objects = [objects](const RaceFrame& frame) { objects->draw(frame); };
        auto hud = std::make_shared<Hud>(files, mod, assets, selection);
        layers.hud = [hud](const RaceFrame& frame) { hud->draw(frame); };
        layers.racers = [racers](const RaceFrame& frame) { racers->draw(frame); };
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
        entrant.laps.relocate(vector(position));
        if (racer && !layers.cpu && cpus) cpus->respawn(racer - 1, jgpt, vector(position));
        return true;
    }

    // Boxes test the poses this tick started from, and draws share the race stream with the CPUs.
    // Empty grid slots, finishers, karts in a cannon and falling or lowering karts neither take
    // boxes nor use items. A mushroom boosts from the next tick. buttons holds each racer's item
    // control as a bit mask.
    void stepItems(RaceFrame& result, unsigned buttons) {
        const auto& start = frames[(index + 1) % frames.size()];
        unsigned active = 0;
        for (unsigned i = 0; i < racers; ++i) {
            const auto& driver = field[i].driver;
            const auto rescue = driver.rescue();
            const bool falling = rescue == course::Driver::Rescue::falling || rescue == course::Driver::Rescue::lowering;
            if (!result.racers[i].finishMs && start.racers[i].state.cannon < 0 && !driver.inCannon() && !falling)
                active |= 1u << i;
        }
        const unsigned used = items.step(start, active, buttons, cpus ? cpus->random() : idleRandom, timing.racing());
        for (unsigned i = 0; i < racers; ++i)
            if (used >> i & 1) field[i].driver.itemBoost(RaceItems::mushroomFrames);
        result.items = items.view();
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
            result.objectClock = result.nextObjectClock = previous.objectClock;
            status.laps = previous.status.laps;
            return result;
        }
        if (timing.countdown()) status.countdown = Timing::raceStart - status.gridTick;
        // Objects update once per simulated tick, before any kart. The race manager's timer starts
        // with the countdown, so GO (grid tick 411) is 240.
        auto clock = physics.clock();
        ++clock.updates;
        clock.raceTimer = std::max(0, timing.gridTick() - int(Timing::countdownStart));
        physics.advance(clock);
        result.objectClock = result.nextObjectClock = clock;
        // Drawing reads this copy, never the physics.
        const auto poses = physics.bridgePoses();
        result.bridgeCount = unsigned(std::min(poses.size(), result.bridges.size()));
        std::copy_n(poses.begin(), result.bridgeCount, result.bridges.begin());
        // A fall counts down before the AI update, which may start a forced rescue of its own.
        std::array<bool, 12> due{};
        if (timing.racing())
            for (unsigned i = 0; i < racers; ++i) due[i] = field[i].driver.fallExpired();
        // Integrate every chassis before resolving contacts between karts.
        std::array<course::DriverInput, 12> inputs{};
        std::array<course::Driver*, 12> drivers{};
        // The player's item control is L. A recording presses its own racer's item button.
        unsigned itemButtons = input.costumePrev && !(ghost && ghostRacer == 0) ? 1 : 0;
        for (unsigned i = 0; i < racers; ++i) {
            drivers[i] = &field[i].driver;
            auto& racer = result.racers[i];
            racer.entry = grid[i];
            racer.place = grid[i].gridSlot + 1;
            auto& controls = inputs[i];
            if (timing.racing() || timing.countdown()) {
                if (ghost && i == ghostRacer) {
                    // The ghost pad (0x80520B9C) replays the recorded direction on every tick,
                    // mirrored like the player's.
                    controls = ghost->at(status.gridTick, timing.racing(), selection.mirror && !retro);
                    if (ghost->item(status.gridTick)) itemButtons |= 1u << i;
                } else if (i == 0 && selection.trial != Trial::none && status.gridTick < trial::firstInputTick) {
                    // A Time Trial reads the player from the first recorded input, as a recording does.
                    itemButtons &= ~1u;
                } else if (i == 0) {
                    controls.accelerate = input.confirm;
                    controls.brake = input.back || input.brake;
                    controls.drift = input.drift || input.costumeNext;
                    controls.steering = steering(input, selection.mirror && !retro);
                    controls.wheel = retro;
                    controls.trick = trick;
                    // Only the analog stick tilts the nose. The D-pad's up and down are tricks.
                    controls.vertical = input.y;
                } else if (layers.cpu && cpus) {
                    controls = layers.cpu(i, field[i].driver.state(), status.gridTick);
                }
            }
            controls.racing = timing.racing();
        }
        if (!layers.cpu && cpus && timing.racing()) {
            // Offline opponents read the previous logical frame before this tick's physics.
            std::span<course::DriverInput, CpuField::count> opponents(inputs.data() + 1, CpuField::count);
            cpus->advance(frames[(index + 1) % frames.size()], status.gridTick, opponents);
            for (unsigned i = 0; i < CpuField::count; ++i)
                if (cpus->opponent(i).rescue) field[i + 1].driver.startFall();
        }
        // The respawn function runs in the kart update, after every AI update of the tick.
        for (unsigned i = 0; i < racers; ++i) result.racers[i].relocated = due[i] && relocate(i);
        if (cpus && (layers.cpu || cpus->hasRoute())) {
            course::Driver::advanceAll(drivers, inputs);
        } else {
            // Stationary slots and Time Trial ghosts do not block the circuit.
            for (unsigned i = 0; i < racers; ++i) drivers[i]->advance(inputs[i]);
        }
        // Keep what drove the player for a replay, through the update that finishes.
        const bool live = selection.trial != Trial::none && !(ghost && ghostRacer == 0);
        if (live && status.gridTick >= trial::firstInputTick && !field.front().laps.finished())
            recorded.push_back({inputs[0], (itemButtons & 1) != 0});
        for (unsigned i = 0; i < racers; ++i) field[i].updatePose(result.racers[i], inputs[i]);
        stepItems(result, itemButtons);
        const auto& local = field.front();
        auto player = local.cameraPlayer();
        if (!local.driver.automaticDrift()) player.driftDirection = local.driver.driftDirection();
        result.view = camera.advance(player);
        // Time Trials have no rank. Every entrant keeps place 1 from its grid slot.
        if (timing.racing() && selection.trial == Trial::none) {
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
        status.elapsedMs = unsigned(local.laps.elapsedMs());
        status.place = result.racers.front().place;
        status.speed = local.driver.state().speed;
        status.wrongWay = local.laps.wrongWay();
        status.lap = unsigned(local.laps.lap());
        status.laps = unsigned(local.laps.totalLaps());
        status.checkpoint = local.laps.checkpoint();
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
std::vector<unsigned> RaceScene::lapTimesMs() const {
    const auto& laps = impl->field.front().laps;
    std::vector<unsigned> times;
    const int completed = laps.finished() ? laps.lap() : laps.lap() - 1;
    for (int lap = 1; lap <= completed; ++lap) times.push_back(unsigned(laps.lapTimeMs(lap)));
    return times;
}

}  // namespace native::race
