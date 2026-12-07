#include "redshell/sdl_input.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace redshell {
namespace {

float stick(Sint16 value) {
    const float v = static_cast<float>(value) / 32767.0f;
    return std::fabs(v) < 0.15f ? 0.0f : std::clamp(v, -1.0f, 1.0f);  // dead zone
}

}  // namespace

SdlInput::~SdlInput() {
    if (gamepad_) SDL_CloseGamepad(gamepad_);
    if (initialized_) SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
}

bool SdlInput::init() {
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
        std::fprintf(stderr, "[input] SDL gamepad support unavailable: %s\n", SDL_GetError());
        return false;
    }
    initialized_ = true;
    open_first_gamepad();
    if (gamepad_) std::printf("[input] gamepad: %s\n", SDL_GetGamepadName(gamepad_));
    return true;
}

void SdlInput::open_first_gamepad(uint32_t skip) {
    int count = 0;
    if (SDL_JoystickID* ids = SDL_GetGamepads(&count)) {
        for (int i = 0; i < count && gamepad_ == nullptr; ++i) {
            if (ids[i] != skip) gamepad_ = SDL_OpenGamepad(ids[i]);
        }
        SDL_free(ids);
    }
}

void SdlInput::handle_event(const SDL_Event& event) {
    if (event.type == SDL_EVENT_GAMEPAD_ADDED && gamepad_ == nullptr) {
        gamepad_ = SDL_OpenGamepad(event.gdevice.which);
        if (gamepad_) std::printf("[input] gamepad connected: %s\n", SDL_GetGamepadName(gamepad_));
    } else if (event.type == SDL_EVENT_GAMEPAD_REMOVED && gamepad_ &&
               SDL_GetGamepadID(gamepad_) == event.gdevice.which) {
        SDL_CloseGamepad(gamepad_);
        gamepad_ = nullptr;
        std::printf("[input] gamepad disconnected\n");
        // Fall back to another gamepad that is still plugged in.
        open_first_gamepad(event.gdevice.which);
        if (gamepad_) std::printf("[input] gamepad: %s\n", SDL_GetGamepadName(gamepad_));
    }
}

InputState SdlInput::state() const {
    InputState state;
    const bool* keys = SDL_GetKeyboardState(nullptr);
    auto key = [keys](SDL_Scancode code) { return keys != nullptr && keys[code]; };
    auto bind = [&state](bool down, uint32_t bit) {
        if (down) state.buttons |= bit;
    };
    bind(key(SDL_SCANCODE_RETURN) || key(SDL_SCANCODE_SPACE) || key(SDL_SCANCODE_Z), button::kA);
    bind(key(SDL_SCANCODE_ESCAPE) || key(SDL_SCANCODE_BACKSPACE) || key(SDL_SCANCODE_X), button::kB);
    bind(key(SDL_SCANCODE_C), button::kX);
    bind(key(SDL_SCANCODE_V), button::kY);
    bind(key(SDL_SCANCODE_TAB), button::kStart);
    bind(key(SDL_SCANCODE_MINUS), button::kMinus);
    bind(key(SDL_SCANCODE_H), button::kHome);
    bind(key(SDL_SCANCODE_Q), button::kL);
    bind(key(SDL_SCANCODE_E), button::kR);
    bind(key(SDL_SCANCODE_LSHIFT) || key(SDL_SCANCODE_RSHIFT), button::kZ);
    bind(key(SDL_SCANCODE_1), button::kOne);
    bind(key(SDL_SCANCODE_2), button::kTwo);
    const bool up = key(SDL_SCANCODE_UP) || key(SDL_SCANCODE_W);
    const bool down = key(SDL_SCANCODE_DOWN) || key(SDL_SCANCODE_S);
    const bool left = key(SDL_SCANCODE_LEFT) || key(SDL_SCANCODE_A);
    const bool right = key(SDL_SCANCODE_RIGHT) || key(SDL_SCANCODE_D);
    bind(up, button::kUp);
    bind(down, button::kDown);
    bind(left, button::kLeft);
    bind(right, button::kRight);
    state.stick_x = static_cast<float>(right) - static_cast<float>(left);
    state.stick_y = static_cast<float>(up) - static_cast<float>(down);
    state.substick_x = static_cast<float>(key(SDL_SCANCODE_L)) - static_cast<float>(key(SDL_SCANCODE_J));
    state.substick_y = static_cast<float>(key(SDL_SCANCODE_I)) - static_cast<float>(key(SDL_SCANCODE_K));
    if (state.buttons & button::kL) state.trigger_l = 1.0f;
    if (state.buttons & button::kR) state.trigger_r = 1.0f;

    if (gamepad_) {
        SDL_Gamepad* pad = gamepad_;
        auto held = [pad](SDL_GamepadButton b) { return SDL_GetGamepadButton(pad, b); };
        bind(held(SDL_GAMEPAD_BUTTON_SOUTH), button::kA);
        bind(held(SDL_GAMEPAD_BUTTON_EAST), button::kB);
        bind(held(SDL_GAMEPAD_BUTTON_WEST), button::kX);
        bind(held(SDL_GAMEPAD_BUTTON_NORTH), button::kY);
        bind(held(SDL_GAMEPAD_BUTTON_START), button::kStart);
        bind(held(SDL_GAMEPAD_BUTTON_BACK), button::kMinus);
        bind(held(SDL_GAMEPAD_BUTTON_GUIDE), button::kHome);
        bind(held(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER), button::kOne);
        bind(held(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER), button::kZ | button::kTwo);
        bind(held(SDL_GAMEPAD_BUTTON_DPAD_UP), button::kUp);
        bind(held(SDL_GAMEPAD_BUTTON_DPAD_DOWN), button::kDown);
        bind(held(SDL_GAMEPAD_BUTTON_DPAD_LEFT), button::kLeft);
        bind(held(SDL_GAMEPAD_BUTTON_DPAD_RIGHT), button::kRight);
        const float lx = stick(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX));
        const float ly = -stick(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY));
        if (lx != 0 || ly != 0) state.stick_x = lx, state.stick_y = ly;
        const float rx = stick(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTX));
        const float ry = -stick(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY));
        if (rx != 0 || ry != 0) state.substick_x = rx, state.substick_y = ry;
        const float lt = std::max(0.0f, stick(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER)));
        const float rt = std::max(0.0f, stick(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER)));
        state.trigger_l = std::max(state.trigger_l, lt);
        state.trigger_r = std::max(state.trigger_r, rt);
        bind(lt > 0.5f, button::kL);
        bind(rt > 0.5f, button::kR);
    }
    return state;
}

}  // namespace redshell
