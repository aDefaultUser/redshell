#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>

namespace native::rider {

struct GridEntry {
    unsigned driverId{}, vehicleId{}, variant{}, gridSlot{};
    bool operator==(const GridEntry&) const = default;
};
using Grid = std::array<GridEntry, 12>;

struct GridSeeds {
    std::uint32_t drivers{}, vehicles{}, variants{};
};

struct GridSettings {
    std::uint32_t unlockLow{}, unlockHigh{};
    bool mixedVehicles{};
    unsigned playerVariant{};
    // Use the three selection-time random seeds for interactive runs.
    // Omitting them reproduces the supplied deterministic GP routes.
    std::optional<GridSeeds> seeds;
};

// The first entry is the player. Slot zero is pole position.
// Keep this grid for the cup and assign new slots from the last race's results.
Grid grandPrixGrid(unsigned driverId, unsigned vehicleId, unsigned engineClass,
                   const std::filesystem::path& modDir = {}, GridSettings settings = {});

}  // namespace native::rider
