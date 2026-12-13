#pragma once

#include <memory>

#include "logic/navigation.hpp"

union SDL_Event;

namespace native {

struct LiveControls {
    port::license::Input input{};
    bool plus{};
};

// Construct after SDL video initialization and destroy before SDL_Quit.
// The window loop owns event pumping and quit shortcuts.
class LiveInput {
public:
    LiveInput();
    ~LiveInput();
    void event(const SDL_Event& event);
    LiveControls tick();

private:
    struct State;
    std::unique_ptr<State> state;
};

}  // namespace native
