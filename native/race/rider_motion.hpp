#pragma once

#include <array>
#include <memory>
#include <string>
#include <vector>

#include "back_motion.hpp"
#include "course_camera.hpp"
#include "rider_model.hpp"
#include "suspension.hpp"

namespace native::rider {

struct Part {
    bool driver{};
    std::string mesh;
    back::Pose pose;  // Eye-space transforms. Project with the race camera.
};

struct Scene {
    std::vector<Part> parts;
    std::string eyeTexture;
};

class Motion {
public:
    Motion(const Racer& racer, const Archive& common);
    ~Motion();
    Motion(Motion&&) noexcept;
    Motion& operator=(Motion&&) noexcept;
    void reset();
    // Advance one simulation tick. A suspended chassis may supply refined
    // body and wheel transforms in world space.
    Scene advance(const course::DriverState& driver, const course::DriverInput& input, const course::View& camera,
                  const course::Transform3* body = nullptr, const std::array<course::WheelState, 4>* wheels = nullptr);

private:
    struct Data;
    std::unique_ptr<Data> data;
};

}  // namespace native::rider
