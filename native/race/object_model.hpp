#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "textures.hpp"

namespace native::object {

using Matrix = std::array<float, 12>;  // Row-major 3x4.
using Vector = std::array<float, 3>;

enum Billboard : unsigned { none, standard, perspective, rotate, perspectiveRotate, upright, perspectiveUpright };

struct Bone {
    std::string name;
    int parent{-1};
    unsigned matrix{}, flags{}, billboard{};
    Vector scale{1, 1, 1}, rotation{}, translation{};  // Rotation in degrees, applied Z * Y * X.
    Matrix inverse{};  // Model space to the bind pose of this bone.
    bool visible{true};
};

struct Sampler {
    std::string texture;
    unsigned wrapS{}, wrapT{}, minFilter{}, magFilter{};
    float bias{};
    float scaleS{1}, scaleT{1}, rotation{}, translateS{}, translateT{};
    unsigned mapping{};  // 0 coordinates, 1 camera environment, 2 projection, 3 light, 4 specular.
};

// A matrix table entry. One bone with weight one transforms bone-space
// vertices. Weighted entries blend model-space vertices through each bone's
// inverse bind matrix.
using Envelope = std::vector<std::pair<unsigned, float>>;

struct Channel {
    std::array<std::uint8_t, 4> material{}, ambient{};
    unsigned color{}, alpha{};  // Lighting control words.
};

// The pixel pipeline state that the material and shader display lists load,
// kept as hardware registers so that the renderer can interpret any material.
struct Material {
    std::string name;
    unsigned cull{}, texgens{}, channels{}, stages{}, indirect{};
    int lightSet{-1}, fogSet{-1};
    bool translucent{};
    bool centered{};      // Texture transforms scale and rotate about the map center (3ds Max).
    std::string problem;  // Why the renderer cannot draw this material, if it cannot.
    std::array<std::uint32_t, 256> bp{};
    // TEV color and constant registers share BP addresses 0xe0 to 0xe7.
    std::array<std::uint32_t, 8> color{}, konst{};
    std::array<std::uint32_t, 8> texgen{}, postgen{};
    std::array<Channel, 2> channel{};
    std::vector<Sampler> samplers;  // Indexed by texture map.
};

struct Vertex {
    Vector position{}, normal{};
    std::array<std::uint8_t, 4> color0{255, 255, 255, 255}, color1{255, 255, 255, 255};
    std::array<std::array<float, 2>, 8> uv{};
    unsigned matrix{};          // Model matrix table entry.
    unsigned positionIndex{}, normalIndex{};  // Array elements, for morph targets.
};

struct Draw {
    unsigned material{}, shape{}, bone{}, priority{};
    bool translucent{};
    std::string positions, normals;  // Arrays used by the shape, for morph targets.
    std::vector<Vertex> triangles;
};

struct Model {
    std::string name;
    std::vector<Bone> bones;
    std::vector<Envelope> matrices;
    std::vector<Material> materials;
    std::vector<Draw> draws;
    std::map<std::string, std::vector<Vector>> positions, normals;
};

struct Levels {
    std::vector<Texture> images;  // Base level first.
    float minLod{}, maxLod{};
};

struct Animations;

// Everything a single object archive member provides.
struct Resource {
    std::map<std::string, Model> models;
    std::map<std::string, Levels> textures;
    std::shared_ptr<const Animations> animations;
};

// Without a model name every model is read. With one, only that model, or the
// archive's only model when none has the name.
Resource loadResource(std::span<const std::uint8_t> brres, std::string_view model = {});

// Clips bound to one model. Frames wrap or hold according to each clip.
class Animator {
public:
    Animator() = default;
    Animator(const Resource& resource, const Model& model, std::string_view clip);
    bool empty() const { return !bound; }
    bool morphs() const;
    float duration() const;
    // Overwrite the animated bone, material and morph state of a copy of the model.
    void apply(Model& model, float frame) const;

private:
    struct Bound;
    std::shared_ptr<const Bound> bound;
};

// Local transform of a bone, scale applied last as in the source model.
Matrix localMatrix(const Bone& bone);
Matrix multiply(const Matrix& a, const Matrix& b);
std::array<float, 2> sincosDegrees(float degrees);

}  // namespace native::object
