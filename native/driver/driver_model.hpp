#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include "back_model.hpp"

namespace native::driver {

struct Resource {
    Bytes brres;
    back::Model model;
};

struct Selection {
    Resource driver;
    Resource vehicle;
    Bytes riderAnimation;
    unsigned driverId{}, vehicleId{1};
    Bytes displayParams;
};

// Use the original ID order for the shared animation and seat tables.
std::string_view driverStem(unsigned id);
std::string_view vehicleStem(unsigned id);
unsigned weightClass(unsigned driverId);  // 0 small, 1 medium, 2 large.

// Retain the driver archive, seat table and one kart package when the
// player moves through the selection grid. Selections are independent.
class Library {
public:
    explicit Library(std::filesystem::path filesDir, std::filesystem::path modDir = {});
    Selection load(std::string_view driver, std::string_view vehicle);
    Selection load(unsigned driverId, unsigned vehicleId);

private:
    std::filesystem::path files, mod;
    Archive stockDrivers, karts;
    std::string activeDriver;
    Bytes character, display;
};

// Missing and skeleton-only accessories have no visible mesh.
std::optional<back::Model> loadAttachment(std::span<const std::uint8_t> brres, std::string_view name);

// Both local profiles start with the same base resources.
Selection loadInitial(const std::filesystem::path& filesDir);

// A numbered skin such as "mr-1" uses modDir/Character. If its kart package
// is absent, the driver's stock kart package supplies the vehicle and motion.
Selection loadSelection(const std::filesystem::path& filesDir, std::string_view driver, std::string_view vehicle,
                        const std::filesystem::path& modDir = {});
Selection loadSelection(const std::filesystem::path& filesDir, unsigned driverId, unsigned vehicleId,
                        const std::filesystem::path& modDir = {});

}  // namespace native::driver
