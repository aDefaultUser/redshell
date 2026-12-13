#pragma once

#include "portrait_geometry.hpp"
#include "textures.hpp"

namespace native::portrait {
using Color = std::array<int, 3>;
struct Profile {
    unsigned hair, brows, eyes;
    Color skinColor, hairColor, eyeColor, shirtColor;
};
const Profile& guestProfile(unsigned guest);

enum class Feature { brows, eyes, mouth };

struct Patch {
    Feature feature;
    std::array<Vertex, 4> corners;
};

using Triangles = std::vector<Vertex>;
struct Head {
    Triangles nose, hair, face, mask, outline;
    Texture faceDetail, noseDetail, eyebrows, eyes, mouth;
    std::array<Patch, 5> features;
};
Head makeHead(const Archive& faceFiles, const HeadPose& pose, unsigned size, const Profile& profile);
std::vector<Texture> clothingTextures(const Archive& bodyFiles);
}  // namespace native::portrait
