#pragma once

// Live controller input from the SDL3 keyboard and the first connected gamepad.
//
// Keyboard: Enter/Space/Z = A, Escape/Backspace/X = B, C = X, V = Y, arrows/WASD =
// d-pad and stick, Tab = Start/+, Minus = -, H = Home, Q/E = L/R, Shift = Z,
// 1/2 = Wii Remote 1/2, I/J/K/L = C-stick.

#include <cstdint>

#include "redshell/input.h"

union SDL_Event;
struct SDL_Gamepad;

namespace redshell {

class SdlInput {
public:
    SdlInput() = default;
    ~SdlInput();
    SdlInput(const SdlInput&) = delete;
    SdlInput& operator=(const SdlInput&) = delete;

    // Starts the SDL gamepad subsystem (SDL video must already be initialized).
    bool init();
    // Tracks gamepads being connected and removed.
    void handle_event(const SDL_Event& event);
    // The combined keyboard and gamepad state right now.
    InputState state() const;
    bool has_gamepad() const { return gamepad_ != nullptr; }

private:
    // Opens the first connected gamepad other than `skip` (an SDL joystick ID; 0 is none).
    void open_first_gamepad(uint32_t skip = 0);

    SDL_Gamepad* gamepad_ = nullptr;
    bool initialized_ = false;
};

}  // namespace redshell
