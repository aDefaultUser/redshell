#include "redshell/sdl_input.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace redshell {
namespace {

float stick(Sint16 value) {
    const float v = static_cast<float>(value) / 32767.0f;
    return std::fabs(v) < 0.15f ? 0.0f : std::clamp(v, -1.0f, 1.0f);  // dead zone
}

// Names a physical gamepad across reconnects: its model, then its serial number when it
// reports one (two identical gamepads), else where it is plugged in.
std::string device_key(SDL_JoystickID id, SDL_Gamepad* gamepad) {
    char guid[33];
    SDL_GUIDToString(SDL_GetGamepadGUIDForID(id), guid, sizeof guid);
    const char* serial = SDL_GetGamepadSerial(gamepad);
    const char* path = SDL_GetGamepadPath(gamepad);
    const char* where = serial && *serial ? serial : path ? path : "";
    return std::string(guid) + "/" + where;
}

const char* gamepad_name(SDL_Gamepad* gamepad) {
    const char* name = SDL_GetGamepadName(gamepad);
    return name ? name : "gamepad";
}

}  // namespace

SdlInput::SdlInput(uint32_t players, std::optional<uint32_t> keyboard_player)
    : players_(std::clamp(players, 1u, kMaxPlayers)),
      keyboard_player_(keyboard_player && *keyboard_player < players_ ? keyboard_player : std::nullopt),
      slots_(players_, keyboard_player_) {}

SdlInput::~SdlInput() {
    for (const Pad& pad : pads_) SDL_CloseGamepad(pad.gamepad);
    if (initialized_) SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
}

bool SdlInput::init() {
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
        std::fprintf(stderr, "[input] SDL gamepad support unavailable: %s\n", SDL_GetError());
        return false;
    }
    initialized_ = true;
    if (keyboard_player_) std::printf("[input] keyboard: player %u\n", *keyboard_player_ + 1);
    int count = 0;
    if (SDL_JoystickID* ids = SDL_GetGamepads(&count)) {
        for (int i = 0; i < count; ++i) connect(ids[i]);
        SDL_free(ids);
    }
    return true;
}

void SdlInput::connect(uint32_t id) {
    // SDL also reports the gamepads init() found as added.
    if (std::ranges::any_of(pads_, [id](const Pad& pad) { return pad.id == id; })) return;
    SDL_Gamepad* gamepad = SDL_OpenGamepad(id);
    if (gamepad == nullptr) {
        std::fprintf(stderr, "[input] cannot open gamepad %u: %s\n", id, SDL_GetError());
        return;
    }
    pads_.push_back({id, gamepad});
    assign(pads_.back());
}

void SdlInput::assign(const Pad& pad) {
    const auto player = slots_.connect(pad.id, device_key(pad.id, pad.gamepad));
    SDL_SetGamepadPlayerIndex(pad.gamepad, player ? static_cast<int>(*player) : -1);
    if (player) {
        std::printf("[input] %s: player %u\n", gamepad_name(pad.gamepad), *player + 1);
    } else {
        std::printf("[input] %s: spare (every player has a gamepad)\n", gamepad_name(pad.gamepad));
    }
}

void SdlInput::disconnect(uint32_t id) {
    const auto it = std::ranges::find(pads_, id, &Pad::id);
    if (it == pads_.end()) return;
    std::printf("[input] %s disconnected\n", gamepad_name(it->gamepad));
    SDL_CloseGamepad(it->gamepad);
    pads_.erase(it);
    if (!slots_.disconnect(id)) return;
    // The first spare still plugged in takes the free player.
    for (const Pad& pad : pads_) {
        if (!slots_.player_of(pad.id)) {
            assign(pad);
            break;
        }
    }
}

void SdlInput::handle_event(const SDL_Event& event) {
    if (event.type == SDL_EVENT_GAMEPAD_ADDED) {
        connect(event.gdevice.which);
    } else if (event.type == SDL_EVENT_GAMEPAD_REMOVED) {
        disconnect(event.gdevice.which);
    }
}

SDL_Gamepad* SdlInput::gamepad_for(uint32_t player) const {
    for (const Pad& pad : pads_) {
        if (slots_.player_of(pad.id) == player) return pad.gamepad;
    }
    return nullptr;
}

InputState SdlInput::state(uint32_t player) const {
    InputState state;
    const bool* keys = keyboard_player_ == player ? SDL_GetKeyboardState(nullptr) : nullptr;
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

    if (SDL_Gamepad* pad = gamepad_for(player)) {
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
