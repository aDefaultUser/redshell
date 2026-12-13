#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "back_model.hpp"

namespace native::back {

using Vector = std::array<float, 3>;

// Sine followed by cosine, in the same interpolation space as the model.
std::array<float, 2> sincosDegrees(float degrees);
struct Transform {
    // Both transforms are row major. project() accepts a local-space point.
    std::array<float, 12> position;
    std::array<float, 9> normal;
    Vector eye(const Vector& point) const;
    Vector direction(const Vector& source) const;
    std::array<float, 4> project(const Vector& point) const;
};

struct Pose {
    std::vector<Transform> matrices;  // Indexed by Vertex::matrix.
};

enum class Backdrop { trophy, watch, flag, balloon };

class Motion {
public:
    Motion(std::span<const std::uint8_t> brres, const Model& model);
    // Count from zero on the first display tick of a new model selection.
    Pose sample(unsigned tick, float fraction = 0) const;
    // The single frame displayed before the first selection is positioned.
    Pose initialWatch() const;
    Backdrop kind() const;

private:
    struct Data;
    std::shared_ptr<const Data> data;
};

}  // namespace native::back
