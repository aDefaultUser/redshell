#pragma once
#include <memory>
#include <string>

#include "back_motion.hpp"
#include "driver_model.hpp"

namespace native::driver {

enum class Phase { idle, confirm, ride };

// Riders keep their animation clock when switching between vehicles that
// share the same seated pose.
unsigned rideFamily(unsigned vehicleId);
struct State {
    Phase phase{Phase::idle};
    unsigned tick{};        // Zero on first frame of the current phase.
    unsigned priorTicks{};  // Number of idle ticks shown before confirming.
    int chosenAt{-1};       // First tick of the ride's confirmation spin, or -1.
    unsigned vehicleAt{};   // Last vehicle change, in ride ticks.
    unsigned rideAt{};      // Last change of rideFamily, in ride ticks.
    float fraction{};       // Fractional pose time for display only.
};
struct Scene {
    back::Pose driver;
    back::Pose vehicle;
    std::string eyeTexture;
    bool driverFirst{};
};

class Motion {
public:
    explicit Motion(const Selection& data);
    Scene sample(State state) const;

private:
    struct Data;
    std::shared_ptr<const Data> data;
};

}  // namespace native::driver
