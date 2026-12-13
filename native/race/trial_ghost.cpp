#include "trial_ghost.hpp"

#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "course_assets.hpp"
#include "driver_model.hpp"
#include "logic/cup_logic.hpp"
#include "trick.hpp"

namespace native::trial {
namespace {

// The racer loader takes drivers below 42 on a vehicle of their own weight class.
bool drivable(const rkg::Header& header) {
    return header.driverId < 42 && header.vehicleId < 36 &&
           driver::weightClass(header.driverId) == header.vehicleId % 3u;
}

std::shared_ptr<const rkg::Ghost> load(const std::filesystem::path& path) {
    std::error_code error;
    if (path.empty() || !std::filesystem::is_regular_file(path, error)) return nullptr;
    auto result = rkg::parseFile(path);
    if (!result || !drivable(result.value->header)) return nullptr;
    return std::make_shared<const rkg::Ghost>(std::move(*result.value));
}

// Retro Rewind numbers its expert ghosts by the track's index in its own regular or custom
// pack, as listed in FolderToTrackName{RT,CT}.txt. Recordings exist for 150cc, the second
// track version at 150cc, and 200cc (menu class 1).
std::optional<rkg::Variant> expertKind(unsigned variant, unsigned engineClass) {
    if (engineClass == 2 && variant < 2) return variant ? rkg::Variant::Version1Cc150 : rkg::Variant::Cc150;
    if (engineClass == 1 && !variant) return rkg::Variant::Cc200;
    return std::nullopt;
}

}  // namespace

std::shared_ptr<const rkg::Ghost> staffGhost(const std::filesystem::path& files, const std::filesystem::path& mod,
                                             unsigned cup, unsigned race, unsigned variant, unsigned engineClass) {
    if (race >= 4) return nullptr;
    if (mod.empty()) {
        const int course = port::cup::courses(false, int(cup))[race];
        if (course < 0) return nullptr;
        const auto path = rkg::findStaffGhost(files / "Race/TimeAttack", std::uint8_t(course), rkg::StaffLevel::Normal);
        return path ? load(*path) : nullptr;
    }
    const auto kind = expertKind(variant, engineClass);
    if (cup >= unsigned(port::cup::retroCount) || !kind) return nullptr;
    const auto course = course::selectGrandPrix(files, mod, cup, race, variant);
    if (course.variant != variant) return nullptr;
    const auto ghosts = mod / "Ghosts";
    const auto tracks = rkg::loadTrackList(ghosts, course.custom ? rkg::TrackSet::Custom : rkg::TrackSet::Retro);
    if (!tracks || course.track >= tracks->size()) return nullptr;
    const auto path = rkg::findExpertGhost(ghosts, (*tracks)[course.track], *kind);
    return path ? load(*path) : nullptr;
}

unsigned courseVariants(const std::filesystem::path& files, const std::filesystem::path& mod, unsigned cup,
                        unsigned race) {
    if (mod.empty()) return 1;
    return course::selectGrandPrix(files, mod, cup, race, 0).variants;
}

GhostInput::GhostInput(std::shared_ptr<const rkg::Ghost> recording) : ghost(std::move(recording)) {
    if (!ghost) throw std::invalid_argument("Time Trial ghost input needs a recording");
    frames = ghost->frames();
}

GhostInput::GhostInput(std::shared_ptr<const Recording> recording) : attempt(std::move(recording)) {
    if (!attempt) throw std::invalid_argument("Time Trial replay needs a recording");
}

bool GhostInput::automaticDrift() const { return attempt ? attempt->automatic : ghost->header.automaticDrift; }
unsigned GhostInput::transmission() const { return attempt ? attempt->transmission : ghost->header.transmission(); }

const rkg::ControllerFrame* GhostInput::frame(unsigned gridTick) const {
    if (gridTick < firstInputTick || gridTick - firstInputTick >= frames.size()) return nullptr;
    return &frames[gridTick - firstInputTick];
}

bool GhostInput::item(unsigned gridTick) const {
    if (attempt) {
        const auto index = std::size_t(gridTick) - firstInputTick;
        return gridTick >= firstInputTick && index < attempt->frames.size() && attempt->frames[index].item;
    }
    const auto* recorded = frame(gridTick);
    return recorded && recorded->held(rkg::kItem);
}

course::DriverInput GhostInput::at(unsigned gridTick, bool racing, bool mirror) const {
    course::DriverInput input;
    if (attempt) {
        const auto index = std::size_t(gridTick) - firstInputTick;
        if (gridTick >= firstInputTick && index < attempt->frames.size()) {
            input = attempt->frames[index].controls;
        } else if (gridTick >= firstInputTick && !attempt->frames.empty()) {
            // Past the finish the player still steers neutral through its own device's filter.
            input.wheel = attempt->frames.back().controls.wheel;
        }
        input.racing = racing;
        return input;
    }
    input.racing = racing;
    const auto* recorded = frame(gridTick);
    if (!recorded) return input;
    const auto& frame = *recorded;
    input.accelerate = frame.held(rkg::kAccelerate);
    input.brake = frame.held(rkg::kBrake);
    input.drift = frame.held(rkg::kDrift);
    input.brakeDrift = frame.held(rkg::kBrakeDrift);
    input.steering = float(int(frame.horizontal) - 7) / 7.f;
    input.vertical = float(int(frame.vertical) - 7) / 7.f;
    input.trick = course::Trick::mirrored(std::uint8_t(frame.trick), mirror);
    return input;
}

}  // namespace native::trial
