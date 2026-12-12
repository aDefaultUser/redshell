#pragma once

// Live controller input for up to four local players from the SDL3 keyboard and gamepads.
//
// The keyboard drives one player (player 1 by default). Each gamepad drives its own
// player: the players without the keyboard first, then the keyboard's, which it shares.
// Assignments survive hotplug (see GamepadSlots); a gamepad beyond the player count
// waits as a spare and takes the first player another gamepad leaves.
//
// Keyboard: Enter/Space/Z = A, Escape/Backspace/X = B, C = X, V = Y, arrows/WASD =
// d-pad and stick, Tab = Start/+, Minus = -, H = Home, Q/E = L/R, Shift = Z,
// 1/2 = Wii Remote 1/2, I/J/K/L = C-stick.

#include <cstdint>
#include <optional>
#include <vector>

#include "redshell/input.h"

union SDL_Event;
struct SDL_Gamepad;

namespace redshell {

class SdlInput {
public:
    // `keyboard_player`: the player the keyboard drives, or nullopt for none.
    explicit SdlInput(uint32_t players = 1, std::optional<uint32_t> keyboard_player = 0);
    ~SdlInput();
    SdlInput(const SdlInput&) = delete;
    SdlInput& operator=(const SdlInput&) = delete;

    // Starts the SDL gamepad subsystem (SDL video must already be initialized) and
    // assigns the gamepads already connected.
    bool init();
    // Tracks gamepads being connected and removed.
    void handle_event(const SDL_Event& event);
    // The player's combined keyboard and gamepad state right now.
    InputState state(uint32_t player = 0) const;
    uint32_t players() const { return players_; }
    bool has_gamepad(uint32_t player = 0) const { return gamepad_for(player) != nullptr; }

private:
    struct Pad {
        uint32_t id;  // SDL joystick instance ID
        SDL_Gamepad* gamepad;
    };

    void connect(uint32_t id);
    void disconnect(uint32_t id);
    // Gives `pad` a free player, if any, and lights its player LED.
    void assign(const Pad& pad);
    SDL_Gamepad* gamepad_for(uint32_t player) const;

    uint32_t players_;
    std::optional<uint32_t> keyboard_player_;
    GamepadSlots slots_;
    std::vector<Pad> pads_;  // open gamepads in connection order, spares included
    bool initialized_ = false;
};

}  // namespace redshell
