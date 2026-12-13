#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "archive.hpp"
#include "textures.hpp"

namespace native::course {
struct Bone {
    std::string name;
    int parent{-1};
    unsigned matrix{}, flags{};
    std::array<float, 3> scale{}, rotation{}, translation{};
    std::array<float, 12> bind{}, inverse{};
};
struct Vertex {
    std::array<float, 3> position{}, normal{};
    std::array<float, 2> uv{}, uv1{};
    std::array<std::uint8_t, 4> color{255, 255, 255, 255};
    unsigned matrix{};
    std::array<std::uint8_t, 4> color1{255, 255, 255, 255};
    std::array<std::array<float, 2>, 6> extraUV{};  // UV2 through UV7.
};
struct Draw {
    std::string name;
    unsigned material{}, bone{}, shape{}, priority{};
    bool translucent{}, hasNormal{}, hasColor{}, hasColor1{};
    unsigned uvCount{};
    std::vector<Vertex> triangles;
    std::vector<unsigned> counts;
};
struct Sampler {
    // A name missing from Model::textures is unbound. The original skips
    // loading that texture map, so it keeps the texture it last held.
    std::string name;
    unsigned unit{}, wrapS{}, wrapT{}, minFilter{}, magFilter{};
    float bias{};
    float scaleS{1}, scaleT{1}, rotation{}, translateS{}, translateT{};
    unsigned mapping{}, uvSet{};
    // The camera and light an environment mapping refers to. Values from 32
    // and 128 respectively name none.
    unsigned cameraRef{}, lightRef{};
    // Texture matrix convention (0 Maya, 2 3ds Max) and the flags for scale
    // one (2), rotation zero (4) and translation zero (8) that select its form.
    unsigned matrixMode{}, srtFlags{};
};
struct Channel {
    std::array<std::uint8_t, 4> material{}, ambient{};
    unsigned colorControl{}, alphaControl{};
};
struct Material {
    std::string name;
    unsigned cull{};
    int lightSet{-1}, fogSet{-1};
    std::vector<Sampler> samplers;
    unsigned channelCount{}, stageCount{};
    std::array<Channel, 2> channels{};
    std::array<std::array<int, 4>, 3> registers{};
    std::array<std::array<int, 4>, 4> konst{};
    Bytes materialData, shaderData;
};
struct Animation;
struct Model {
    std::string name;
    std::vector<Bone> bones;
    std::vector<Material> materials;
    std::vector<Draw> draws;
    std::map<std::string, std::vector<Texture>> textures;
    // Authored min and max sampling levels can select a subset of the mip chain.
    std::map<std::string, std::array<float, 2>> lod;
    std::shared_ptr<const Animation> animation;
};
struct Models {
    Model road, sky;
};
Model loadModel(std::span<const std::uint8_t> brres, std::string_view name = {});
Models loadCourseModels(const Archive& archive);

// Tick is the absolute animation time since the course scene started.
void animate(Model& model, float tick);
// Two rows, three columns. Apply to (u,v,1), or after the camera mapping.
std::array<float, 6> textureMatrix(const Sampler& sampler);
// Light environment mapping (mode 3), from the light's position as lighting
// sees it and the row-major world-to-camera matrix. Two rows, four columns.
// Apply to (x,y,z,1) of the unit camera-space normal.
std::array<float, 8> lightTextureMatrix(const Sampler& sampler, const std::array<float, 3>& light,
                                        const std::array<float, 12>& view);
}  // namespace native::course
