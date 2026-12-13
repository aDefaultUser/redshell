#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

#include "course_physics.hpp"
#include "rkg.hpp"

// Recorded Time Trials input: locating the supplied ghost for a course and
// turning its controller frames into driver input.
namespace native::trial {

// Physics tick k of the race reads recorded frame k, and the first racing update
// reads frame 239, the measured GO input index with no shift. The port's
// first racing update is grid tick 411, so frame 0 belongs to grid tick 172.
inline constexpr unsigned firstInputTick = 172;

// The normal staff ghost on the PAL disc, or the Retro Rewind expert ghost of the
// regular or custom track for the class and track version. Null when the files have
// none, it does not parse, or its driver and vehicle cannot race together.
std::shared_ptr<const rkg::Ghost> staffGhost(const std::filesystem::path& files, const std::filesystem::path& mod,
                                             unsigned cup, unsigned race, unsigned variant, unsigned engineClass);
// Track versions of a Grand Prix course. Always one on the PAL disc.
unsigned courseVariants(const std::filesystem::path& files, const std::filesystem::path& mod, unsigned cup,
                        unsigned race);

// One update of the player's controls exactly as the race applied them, with the item button.
struct RecordedInput {
    course::DriverInput controls;
    bool item{};
};

// An attempt held in memory for Retry and Watch Replay: the controls from grid tick
// firstInputTick through the finish, the racer and handling that drove them, and the
// result. Live analog steering is finer than the ghost format, so frames stay exact.
struct Recording {
    unsigned driver{}, vehicle{}, costume{}, transmission{};
    bool automatic{};
    std::vector<RecordedInput> frames;
    unsigned finishMs{};
    std::vector<unsigned> lapsMs;
};

// Recorded frames map straight to the controls without the wheel filter: accelerate,
// brake, drift and brake drift bits, (h - 7) / 7 steering, (v - 7) / 7 vertical stick and the
// unmirrored trick direction, which a bike's wheelie also reads. Frames past the recording are neutral,
// and past a session attempt they keep its steering filter as live controls do.
class GhostInput {
public:
    explicit GhostInput(std::shared_ptr<const rkg::Ghost> ghost);
    // An attempt of this session replays its exact controls, already mirrored when it was
    // recorded. A ghost file's trick direction is mirrored with the race.
    explicit GhostInput(std::shared_ptr<const Recording> attempt);
    course::DriverInput at(unsigned gridTick, bool racing, bool mirror) const;
    // The recorded item button, its own racer's item control.
    bool item(unsigned gridTick) const;
    bool automaticDrift() const;
    // The recording's own Retro Rewind transmission.
    unsigned transmission() const;

private:
    const rkg::ControllerFrame* frame(unsigned gridTick) const;

    std::shared_ptr<const rkg::Ghost> ghost;
    std::vector<rkg::ControllerFrame> frames;
    std::shared_ptr<const Recording> attempt;
};

}  // namespace native::trial
