#pragma once

#include <functional>
#include <vector>

#include "../back/back_renderer.hpp"
#include "../menu/menu_draw.hpp"

namespace native::menu {
class Renderer;
}

namespace native::subframes {

struct Batch {
    menu::Renderer* renderer{};
    menu::DrawList quads;
};

// Record primitives, not display pixels. A queued page may decode its next
// movie or portrait early, but its textures must change only on its own tick.
struct Frame {
    std::vector<Batch> batches;
    back::BackRenderer* model{};
    back::BackSelection pose{};
    std::vector<std::function<void()>> uploads;
    std::function<void(float)> preview;
    bool deferred{};
};

inline thread_local Frame* recording{};

}  // namespace native::subframes
