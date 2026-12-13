#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "archive.hpp"
#include "textures.hpp"

namespace native::back {
struct Bone {
    std::string name;
    int parent{-1};
    unsigned matrix{};
    unsigned flags{};
    std::array<float, 3> scale{}, rotation{}, translation{};
    std::array<float, 12> bind{}, inverse{};
};
struct Influence {
    unsigned bone{};
    float weight{};
};
struct Vertex {
    std::array<float, 3> position{}, normal{};
    std::array<float, 2> uv{};
    std::array<std::uint8_t, 4> color{255, 255, 255, 255};
    unsigned matrix{};
};
struct Draw {
    unsigned material{}, bone{}, shape{};
    bool translucent{};
    std::vector<Vertex> triangles;
    // One count per original primitive, in submitted order, before expansion.
    std::vector<unsigned> counts;
    // The first reflection slot survives into the next rigid draw.
    std::optional<unsigned> reflectionMatrix{};
};
struct Sampler {
    std::string name;
    unsigned unit{}, wrapS{}, wrapT{}, minFilter{}, magFilter{};
    float bias{};
    float scaleS{1}, scaleT{1}, rotation{}, translateS{}, translateT{};
    unsigned mapping{};  // 0 uses the mesh UV, 1 uses the environment map.
};
struct Channel {
    std::array<std::uint8_t, 4> material{}, ambient{};
    unsigned colorControl{}, alphaControl{};
};
struct Material {
    std::string name;
    unsigned cull{};
    int lightSet{-1};
    std::vector<Sampler> samplers;
    unsigned channelCount{}, stageCount{};
    std::array<Channel, 2> channels{};
    std::array<std::array<int, 4>, 3> registers{};
    std::array<std::array<int, 4>, 4> konst{};
};
struct Model {
    std::vector<Bone> bones;
    // A vertex uses its bone pose directly for zero or one influence. Only
    // multi-bone entries blend poses after applying each inverse bind matrix.
    std::vector<std::vector<Influence>> envelopes;
    std::vector<Material> materials;
    std::vector<Draw> draws;
    std::map<std::string, std::vector<Texture>> textures;
};
// Read one of the four single-player menu resources in BackModel.szs.
// The result owns its geometry, material state and decoded texture levels.
Model loadModel(std::span<const std::uint8_t> brres);
}  // namespace native::back
