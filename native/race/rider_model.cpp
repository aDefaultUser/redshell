#include "rider_model.hpp"

#include <stdexcept>
#include <utility>

namespace native::rider {

std::map<std::string, back::Model> readModels(std::span<const std::uint8_t> data);
namespace {

namespace fs = std::filesystem;

Resource decode(Bytes bytes, bool rider, const fs::path& filesDir) {
    Resource result;
    std::optional<back::Model> stock;
    for (auto& [name, model] : readModels(bytes)) {
        // Two custom low-detail models refer to a shared stock texture
        // without embedding it. Resolve only the exact named disc image.
        for (const auto& material : model.materials) {
            for (const auto& sampler : material.samplers) {
                if (model.textures.contains(sampler.name)) continue;
                if (name != "model_lod" || (sampler.name != "teresa_tx_64" && sampler.name != "lm_1"))
                    throw std::runtime_error("Missing race part texture " + sampler.name);
                if (!stock) {
                    const auto archive = loadArchive(filesDir / "Race/Kart/ldf_kart-kt.szs");
                    stock = driver::loadAttachment(archive.at("driver_model.brres"), "model_lod");
                }
                model.textures.emplace(sampler.name, stock.value().textures.at(sampler.name));
            }
        }
        auto programs = driver::readMaterials(bytes, model, name);
        result.meshes.emplace(name, Mesh{std::move(model), std::move(programs)});
    }
    if (rider) {
        if (!result.meshes.contains("model") || !result.meshes.contains("model_lod"))
            throw std::runtime_error("Missing race driver mesh");
    } else if (!result.meshes.contains("body") || !result.meshes.contains("shadow")) {
        throw std::runtime_error("Missing race vehicle mesh");
    }
    result.brres = std::move(bytes);
    return result;
}

}  // namespace

Racer loadRacer(const fs::path& filesDir, unsigned driverId, unsigned vehicleId, const fs::path& modDir,
                unsigned variant) {
    if (driverId >= 42 || vehicleId >= 36 || driver::weightClass(driverId) != vehicleId % 3)
        throw std::invalid_argument("Incompatible driver and race vehicle");
    std::string name(driver::vehicleStem(vehicleId));
    name += "-";
    name += driver::driverStem(driverId);
    auto directory = filesDir / "Race/Kart";
    if (variant) {
        if (modDir.empty() || variant > 9 || driverId >= 24) throw std::invalid_argument("Invalid race driver variant");
        directory = modDir / "Character";
        name += "-" + std::to_string(variant);
    } else if (driverId >= 24 && (driverId - 24) % 6 >= 4) {
        if (modDir.empty()) throw std::invalid_argument("Mii C outfits require a character pack");
        directory = modDir / "Character/MiiOutfitC";
    }

    auto archive = loadArchive(directory / (name + ".szs"));
    auto& ik = archive.at("IKParam.ikp");
    if (ik.size() != 272) throw std::runtime_error("Invalid race driver IK parameters");
    return {driverId,
            vehicleId,
            variant,
            decode(std::move(archive.at("driver_model.brres")), true, filesDir),
            decode(std::move(archive.at("kart_model.brres")), false, filesDir),
            std::move(ik)};
}

}  // namespace native::rider
