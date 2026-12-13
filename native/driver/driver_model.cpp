#include "driver_model.hpp"

#include <algorithm>
#include <array>
#include <stdexcept>
#include <string>
#include <utility>

namespace native::driver {
namespace {

namespace fs = std::filesystem;
using Name = std::string_view;
constexpr std::array<Name, 48> drivers{
    "mr",       "bpc",      "wl",       "kp",       "bds",      "ka",       "bmr",      "lg",
    "ko",       "dk",       "ys",       "wr",       "blg",      "kk",       "nk",       "ds",
    "pc",       "ca",       "dd",       "kt",       "jr",       "bk",       "fk",       "rs",
    "sa_mii_m", "sa_mii_f", "sb_mii_m", "sb_mii_f", "sc_mii_m", "sc_mii_f", "ma_mii_m", "ma_mii_f",
    "mb_mii_m", "mb_mii_f", "mc_mii_m", "mc_mii_f", "la_mii_m", "la_mii_f", "lb_mii_m", "lb_mii_f",
    "lc_mii_m", "lc_mii_f", "m_mii",    "s_mii",    "l_mii",    "pc_menu",  "ds_menu",  "rs_menu"};
constexpr std::array<Name, 36> vehicles{
    "sdf_kart", "mdf_kart", "ldf_kart", "sa_kart", "ma_kart", "la_kart", "sb_kart", "mb_kart", "lb_kart",
    "sc_kart",  "mc_kart",  "lc_kart",  "sd_kart", "md_kart", "ld_kart", "se_kart", "me_kart", "le_kart",
    "sdf_bike", "mdf_bike", "ldf_bike", "sa_bike", "ma_bike", "la_bike", "sb_bike", "mb_bike", "lb_bike",
    "sc_bike",  "mc_bike",  "lc_bike",  "sd_bike", "md_bike", "ld_bike", "se_bike", "me_bike", "le_bike"};
constexpr std::array<unsigned, 24> sizes{1, 0, 2, 2, 0, 0, 0, 1, 0, 2, 1, 2, 0, 0, 0, 1, 1, 1, 1, 2, 1, 2, 2, 2};

template <std::size_t N>
unsigned idFor(const std::array<Name, N>& names, Name key) {
    const auto found = std::find(names.begin(), names.end(), key);
    if (found == names.end()) throw std::invalid_argument("Unknown menu model name");
    return unsigned(found - names.begin());
}

const Bytes& member(const Archive& archive, const std::string& name) {
    const auto it = archive.find(name);
    if (it == archive.end() || it->second.empty()) throw std::runtime_error("Missing menu model resource " + name);
    return it->second;
}

Resource decode(Bytes brres) {
    auto model = back::loadModel(brres);
    return {std::move(brres), std::move(model)};
}

Bytes driverData(Archive& stock, const fs::path& directory, const fs::path& modDir, const std::string& skin,
                 const std::string& base) {
    if (!modDir.empty()) {
        const auto file = modDir / "Character/Driver" / (skin + ".brres");
        if (fs::is_regular_file(file)) return readFile(file);
    }
    if (skin != base) throw std::runtime_error("Missing driver skin " + skin);
    if (stock.empty()) stock = loadArchive(directory / "Driver.szs");
    const auto name = stock.contains(base + ".brres") ? base : base + "_menu";
    return member(stock, name + ".brres");
}

}  // namespace

Name driverStem(unsigned id) { return drivers.at(id); }
Name vehicleStem(unsigned id) { return vehicles.at(id); }

unsigned weightClass(unsigned id) {
    if (id < sizes.size()) return sizes[id];
    if (id < 42) return (id - 24) / 6;
    constexpr std::array<unsigned, 6> aliases{1, 0, 2, 1, 1, 2};
    return aliases.at(id - 42);
}

Library::Library(fs::path filesDir, fs::path modDir) : files(std::move(filesDir)), mod(std::move(modDir)) {}

Selection Library::load(Name driver, Name vehicle) {
    const auto suffix = driver.find('-');
    if (suffix != Name::npos && (driver.size() != suffix + 2 || driver.back() < '1' || driver.back() > '9'))
        throw std::invalid_argument("Invalid driver variant");
    const auto key = driver.substr(0, suffix);
    const auto driverId = idFor(drivers, key), vehicleId = idFor(vehicles, vehicle);
    if (driverId >= 42 || weightClass(driverId) != vehicleId % 3)
        throw std::invalid_argument("Incompatible driver and vehicle");
    if (display.empty()) {
        const auto parameters = loadArchive((mod.empty() ? files / "Scene" : mod) / "UI/MenuSingle.szs");
        const std::string tableName = "parameter/kartDriverDispParam.bin";
        const auto& data = member(parameters, tableName);
        constexpr std::array<std::uint8_t, 8> header{0, 0, 0, 36, 0, 0, 0, 48};
        if (data.size() != 8 + 36 * 48 * 56 || !std::equal(header.begin(), header.end(), data.begin()))
            throw std::runtime_error("Invalid driver seat table");
        display = data;
    }
    if (activeDriver != driver) {
        const std::string skin(driver), base(key);
        const auto directory = files / "Scene/Model";
        auto bytes = driverData(stockDrivers, directory, mod, skin, base);
        auto package = directory / "Kart" / (base + "-allkart.szs");
        if (!mod.empty()) {
            const auto custom = mod / "Character/AllKart" / (skin + "-allkart.szs");
            if (fs::is_regular_file(custom)) package = custom;
        }
        auto incoming = loadArchive(package);
        activeDriver = skin;
        character = std::move(bytes);
        karts = std::move(incoming);
    }
    return {decode(character),
            decode(member(karts, std::string(vehicle) + ".brres")),
            member(karts, "driver_anim.brres"),
            driverId,
            vehicleId,
            display};
}

Selection Library::load(unsigned driverId, unsigned vehicleId) {
    return load(driverStem(driverId), vehicleStem(vehicleId));
}

Selection loadSelection(const fs::path& filesDir, Name driver, Name vehicle, const fs::path& modDir) {
    return Library(filesDir, modDir).load(driver, vehicle);
}

Selection loadSelection(const fs::path& filesDir, unsigned driverId, unsigned vehicleId, const fs::path& modDir) {
    return loadSelection(filesDir, driverStem(driverId), vehicleStem(vehicleId), modDir);
}

Selection loadInitial(const fs::path& filesDir) { return loadSelection(filesDir, 0u, 1u); }

}  // namespace native::driver
