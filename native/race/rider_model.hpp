#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "driver_material.hpp"
#include "driver_model.hpp"

namespace native::rider {

struct Mesh {
    back::Model model;
    std::vector<driver::MaterialProgram> programs;
};

struct Resource {
    Bytes brres;
    std::map<std::string, Mesh> meshes;
};

struct Racer {
    unsigned driverId{}, vehicleId{}, variant{};
    Resource driver, vehicle;
    Bytes ik;
};

// A variant of zero uses the default driver. Numbered variants refer to
// the matching additional race package in the mod's Character directory.
Racer loadRacer(const std::filesystem::path& filesDir, unsigned driverId, unsigned vehicleId,
                const std::filesystem::path& modDir = {}, unsigned variant = 0);

}  // namespace native::rider
