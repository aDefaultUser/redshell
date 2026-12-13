// Session attempt replay at the edges of its recorded frames.
#include <cstdio>
#include <memory>
#include <string>

#include "trial_ghost.hpp"

using namespace native;

namespace {

int failures = 0;
void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        std::printf("FAIL %s\n", what.c_str());
    }
}

bool neutral(const course::DriverInput& input) {
    return !input.accelerate && !input.brake && !input.drift && input.steering == 0 && input.vertical == 0 &&
           !input.trick && !input.cpu;
}

trial::RecordedInput frame(bool wheel) {
    trial::RecordedInput recorded;
    recorded.controls.accelerate = recorded.controls.drift = true;
    recorded.controls.steering = -.75f;
    recorded.controls.vertical = .5f;
    recorded.controls.trick = 3;
    recorded.controls.wheel = wheel;
    recorded.item = true;
    return recorded;
}

trial::GhostInput replay(unsigned count, bool wheel) {
    auto attempt = std::make_shared<trial::Recording>();
    attempt->frames.assign(count, frame(wheel));
    return trial::GhostInput(std::shared_ptr<const trial::Recording>(attempt));
}

void testFilterAfterFinish() {
    constexpr unsigned first = trial::firstInputTick, count = 3;
    for (const bool wheel : {true, false}) {
        const auto input = replay(count, wheel);
        const std::string mode = wheel ? "wheel " : "stick ";
        // Before the first recorded input the controls stay at their defaults.
        const auto early = input.at(first - 1, false, false);
        check(neutral(early) && !early.wheel && !early.racing && !input.item(first - 1), mode + "before recording");
        for (unsigned i = 0; i < count; ++i) {
            const auto during = input.at(first + i, true, false);
            check(during.accelerate && during.drift && during.steering == -.75f && during.vertical == .5f &&
                      during.trick == 3 && during.wheel == wheel && during.racing && input.item(first + i),
                  mode + "recorded frame " + std::to_string(i));
        }
        // Past the last frame everything is neutral but the device's steering filter.
        for (const unsigned tick : {first + count, first + count + 1, first + count + 500}) {
            const auto after = input.at(tick, true, false);
            check(neutral(after) && after.wheel == wheel && after.racing && !input.item(tick),
                  mode + "neutral at " + std::to_string(tick));
        }
    }
    // An empty attempt has no device to keep.
    const auto empty = replay(0, false);
    for (const unsigned tick : {first - 1, first, first + 10}) {
        const auto input = empty.at(tick, true, false);
        check(neutral(input) && !input.wheel && !empty.item(tick), "empty at " + std::to_string(tick));
    }
}

}  // namespace

int main() {
    testFilterAfterFinish();
    if (failures) {
        std::printf("%d failures\n", failures);
        return 1;
    }
    std::printf("trial ghost checks passed\n");
    return 0;
}
