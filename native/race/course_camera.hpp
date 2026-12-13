#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <span>

#include "archive.hpp"

namespace native::course {

struct GridSlot {
    std::array<float, 3> position, rotation;  // XYZ angles in degrees
};

// The pole position is slot zero. The first Grand Prix race starts the driver in slot 11.
GridSlot startingGrid(std::span<const std::uint8_t> kmp, unsigned slot, unsigned count = 12);

struct CameraPlayer {
    // Use the dynamics pivot and movement direction (DriverState::position and direction).
    std::array<float, 3> position{}, forward{0, 0, 1}, up{0, 1, 0};
    float speed{};
    bool grounded{true}, boosting{}, rearView{};
    int driftDirection{};
    unsigned boostSlot{2};
};

struct View {
    std::array<float, 12> view;  // Row-major world-to-camera axes and translation.
    std::array<float, 16> projection;
    std::array<float, 3> eye, target, up;
    float fovY, aspect, nearPlane, farPlane;
};

View inBetween(const View& first, const View& second, float fraction);

class Camera {
public:
    // KMP alone provides the flyover and a default chase lens. The archive adds the grid pan and vehicle settings.
    explicit Camera(std::span<const std::uint8_t> kmp, float aspect = 832.f / 456);
    Camera(std::span<const std::uint8_t> kmp, const Archive& common, unsigned vehicle = 1, float aspect = 832.f / 456,
           unsigned slot = 11, unsigned count = 12);
    // A grid pan around a given start, as a battle entrant's numbered start point.
    Camera(std::span<const std::uint8_t> kmp, const Archive& common, unsigned vehicle, float aspect,
           const GridSlot& start);
    ~Camera();
    Camera(Camera&&) noexcept;
    Camera& operator=(Camera&&) noexcept;
    // Advance one camera tick. Skipping an opening yields the first grid view immediately.
    View advance(const CameraPlayer& player, bool skip = false);
    bool opening() const;
    unsigned openingDuration() const;
    unsigned shotIndex() const;
    // Supply the initial spawn before the first physics update to seed the chase camera.
    void beginGrid(const CameraPlayer& initialPlayer);
    void reset();

private:
    struct State;
    std::unique_ptr<State> state;
};

}  // namespace native::course
