#pragma once

#include <cstdint>
#include <functional>
#include <iosfwd>
#include <memory>
#include <optional>
#include <span>
#include <string>

#include "live_input.hpp"

namespace native {

struct PresentationStats {
    std::uint64_t ticks{}, submitted{}, game{}, interpolated{}, missed{}, skipped{}, unchanged{};
    double seconds{}, target{}, refresh{};
    std::string backend, driver;
    void report(std::ostream& out) const;
};

class Presentation {
public:
    using Pixels = std::span<const std::uint8_t>;
    using Step = std::function<bool(LiveControls)>;
    using Render = std::function<Pixels(float)>;

    // Zero selects the current display rate. nullopt locks to the game clock.
    explicit Presentation(const char* title, std::optional<unsigned> fps = 0);
    ~Presentation();

    // Advance logic and audio once per step. Return false to end the loop.
    // Render receives 0 for a new game frame or a fraction in (0,1) for motion.
    // Return 608 x 456 RGBA bytes or an empty span to skip the submission.
    PresentationStats run(unsigned limit, const Step& step, const Render& render);

private:
    struct State;
    std::unique_ptr<State> state;
};

}  // namespace native
