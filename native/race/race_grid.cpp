#include "race_grid.hpp"

#include <stdexcept>
#include <string>

#include "driver_model.hpp"
#include "logic/driver_logic.hpp"
#include "logic/kart_logic.hpp"

namespace native::rider {
namespace {

struct Random {
    std::uint64_t state;
    unsigned draw(unsigned count) {
        state = state * 0x690379b2b2e3d431ULL + 0x508ebd;
        return unsigned(((state >> 32) * count) >> 32);
    }
};

// The offline routes advance three independent clocks at character
// confirmation, vehicle confirmation and the start of race loading.
constexpr GridSeeds palSeeds{0x06ccf872, 0x0a2802b7, 0};
constexpr GridSeeds retroSeeds{0x07f8c64f, 0x01a0d569, 0x0ae80df4};

void pickDrivers(Grid& grid, Random random, bool retro, std::uint32_t flags) {
    const port::driver::Roster roster(retro, flags);
    std::array<bool, 24> available{};
    for (int i = 0; i < roster.count(); ++i) {
        int driver = roster.driver(i);
        if (driver >= 0 && driver < 24) available[driver] = true;
    }
    std::array<unsigned, 3> count{};
    for (unsigned i = 0; i < grid.size(); ++i) {
        auto& driverId = grid[i].driverId;
        if (i) {
            do {
                driverId = random.draw(24);
            } while (!available[driverId] || count[driver::weightClass(driverId)] == 4);
        }
        if (driverId < available.size()) available[driverId] = false;
        ++count[driver::weightClass(driverId)];
        grid[i].gridSlot = unsigned(grid.size()) - 1 - i;
    }
}

void pickVehicles(Grid& grid, Random random, bool karts, bool bikes, std::uint32_t flags) {
    const port::kart::Unlocks unlocked{flags};
    for (unsigned i = 1; i < grid.size(); ++i) {
        auto& entry = grid[i];
        const auto size = driver::weightClass(entry.driverId);
        for (;;) {
            const auto row = random.draw(12);
            const bool bike = row >= 6;
            if (!(bike ? bikes : karts)) continue;
            if (!unlocked.available(int(size), bike, int(row % 6))) continue;
            entry.vehicleId = 3 * row + size;
            break;
        }
    }
}

void pickSkins(Grid& grid, Random random, const std::filesystem::path& modDir) {
    const auto directory = modDir / "Character/Driver";
    for (unsigned i = 1; i < grid.size(); ++i) {
        auto& entry = grid[i];
        const std::string stem(driver::driverStem(entry.driverId));
        std::array<unsigned, 10> choices{};
        unsigned count = 1;  // The stock driver occupies the first slot.
        for (unsigned variant = 1; variant < choices.size(); ++variant) {
            if (std::filesystem::is_regular_file(directory / (stem + "-" + std::to_string(variant) + ".brres")))
                choices[count++] = variant;
        }
        entry.variant = choices[random.draw(count)];
    }
}

}  // namespace

Grid grandPrixGrid(unsigned driverId, unsigned vehicleId, unsigned engineClass, const std::filesystem::path& modDir,
                   GridSettings settings) {
    const bool retro = !modDir.empty();
    if (driverId >= 42 || vehicleId >= 36 || driver::weightClass(driverId) != vehicleId % 3 || engineClass > 3 ||
        (settings.playerVariant && (!retro || settings.playerVariant > 9 || driverId >= 24)))
        throw std::invalid_argument("Invalid Grand Prix entry");

    const auto seeds = settings.seeds.value_or(retro ? retroSeeds : palSeeds);
    Grid grid{};
    grid.front() = {driverId, vehicleId, settings.playerVariant, 11};
    pickDrivers(grid, {seeds.drivers}, retro, settings.unlockLow);
    const bool mixed = retro || settings.mixedVehicles || engineClass >= 2;
    bool karts = true, bikes = true;
    switch (settings.vehicles) {
        case Vehicles::byClass:
            karts = mixed || engineClass == 0;
            bikes = mixed || engineClass == 1;
            break;
        case Vehicles::karts: bikes = false; break;
        case Vehicles::bikes: karts = false; break;
        case Vehicles::both: break;
    }
    pickVehicles(grid, {seeds.vehicles}, karts, bikes, retro ? 0xffffffffu : settings.unlockHigh);
    if (retro) pickSkins(grid, {seeds.variants}, modDir);
    return grid;
}

}  // namespace native::rider
