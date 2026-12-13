#include "live_input.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <map>
#include <utility>

namespace native {
namespace {
enum Action : unsigned {
    confirm = 1,
    back = 2,
    plus = 4,
    up = 8,
    down = 16,
    left = 32,
    right = 64,
    costumePrev = 128,
    costumeNext = 256,
    brake = 512,
    drift = 1024,
    trickUp = 2048,
    trickDown = 4096,
    trickLeft = 8192,
    trickRight = 16384,
};

struct Binding {
    Uint32 code;
    Action action;
};

constexpr Binding keys[] = {
    {SDLK_RETURN, confirm}, {SDLK_KP_ENTER, confirm}, {SDLK_2, confirm},      {SDLK_A, confirm},
    {SDLK_SPACE, confirm},  {SDLK_Z, confirm},        {SDLK_BACKSPACE, back}, {SDLK_1, back},
    {SDLK_B, back},         {SDLK_X, back},           {SDLK_TAB, plus},       {SDLK_PLUS, plus},
    {SDLK_EQUALS, plus},    {SDLK_KP_PLUS, plus},     {SDLK_UP, up},          {SDLK_DOWN, down},
    {SDLK_LEFT, left},      {SDLK_RIGHT, right},      {SDLK_Q, costumePrev},  {SDLK_E, costumeNext},
    {SDLK_S, brake},        {SDLK_D, drift},          {SDLK_LSHIFT, drift},   {SDLK_RSHIFT, drift},
    {SDLK_I, trickUp},      {SDLK_K, trickDown},      {SDLK_J, trickLeft},    {SDLK_L, trickRight},
    {SDLK_KP_8, trickUp},   {SDLK_KP_2, trickDown},   {SDLK_KP_4, trickLeft}, {SDLK_KP_6, trickRight},
};

constexpr Binding buttons[] = {
    {SDL_GAMEPAD_BUTTON_SOUTH, confirm},    {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, costumeNext},
    {SDL_GAMEPAD_BUTTON_EAST, back},        {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, costumePrev},
    {SDL_GAMEPAD_BUTTON_START, plus},       {SDL_GAMEPAD_BUTTON_DPAD_UP, up},
    {SDL_GAMEPAD_BUTTON_DPAD_DOWN, down},   {SDL_GAMEPAD_BUTTON_DPAD_LEFT, left},
    {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, right}, {SDL_GAMEPAD_BUTTON_WEST, drift},
};

constexpr Binding triggers[] = {
    {SDL_GAMEPAD_AXIS_LEFT_TRIGGER, brake},
    {SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, drift},
};

// Right stick flicks request tricks, away from the left stick and D-pad that steer. Codes
// index the stick directions.
constexpr Binding flicks[] = {{0, trickUp}, {1, trickDown}, {2, trickLeft}, {3, trickRight}};

// Track physical bindings separately so releasing one alias cannot release another.
template <auto& bindings>
struct Digital {
    std::array<bool, std::size(bindings)> held{};
    unsigned taps{};

    unsigned mask() const {
        unsigned result = 0;
        for (std::size_t i = 0; i < held.size(); ++i)
            if (held[i]) result |= bindings[i].action;
        return result;
    }

    unsigned sampleTaps(unsigned previous) {
        // A tap can begin and end between ticks. If the last tick was down,
        // expose a release first, then deliver the tap on the following tick.
        return std::exchange(taps, previous & taps);
    }

    void set(Uint32 code, bool pressed, unsigned alreadyHeld) {
        for (std::size_t i = 0; i < held.size(); ++i) {
            if (bindings[i].code != code) continue;
            if (pressed && !held[i]) taps |= bindings[i].action & ~alreadyHeld;
            held[i] = pressed;
            return;
        }
    }
};

float axis(Sint16 raw) { return raw < 0 ? float(raw) / 32768.f : float(raw) / 32767.f; }

struct Pad {
    std::unique_ptr<SDL_Gamepad, decltype(&SDL_CloseGamepad)> handle;
    Digital<buttons> digital{};
    bool waitForCenter{};
    Digital<triggers> analog{};
    std::array<bool, std::size(triggers)> waitForRelease{};
    Digital<flicks> flick{};
    bool waitForFlickCenter{};

    static constexpr Sint16 triggerOn = 16384, triggerOff = 8192;
    void trigger(Uint32 code, Sint16 value, unsigned alreadyHeld) {
        for (std::size_t i = 0; i < analog.held.size(); ++i) {
            if (code != triggers[i].code) continue;
            if (value <= triggerOff) waitForRelease[i] = false;
            if (!waitForRelease[i] && (value >= triggerOn || value <= triggerOff))
                analog.set(code, value >= triggerOn, alreadyHeld);
            return;
        }
    }

    // One direction at a time with the same hysteresis as the triggers. A stick held off center
    // when focus returns waits for the center first.
    void flickTo(Sint16 x, Sint16 y, unsigned alreadyHeld) {
        const int ax = std::abs(int(x)), ay = std::abs(int(y));
        if (std::max(ax, ay) <= triggerOff) waitForFlickCenter = false;
        if (waitForFlickCenter) return;
        int direction = -1;
        if (std::max(ax, ay) >= triggerOn) direction = ay >= ax ? (y < 0 ? 0 : 1) : (x < 0 ? 2 : 3);
        if (direction < 0 && std::max(ax, ay) > triggerOff) return;
        for (Uint32 code = 0; code < std::size(flicks); ++code) flick.set(code, int(code) == direction, alreadyHeld);
    }

    std::array<Sint16, 2> rightStick() const {
        return {SDL_GetGamepadAxis(handle.get(), SDL_GAMEPAD_AXIS_RIGHTX),
                SDL_GetGamepadAxis(handle.get(), SDL_GAMEPAD_AXIS_RIGHTY)};
    }

    Sint16 pressure(std::size_t index) const {
        return SDL_GetGamepadAxis(handle.get(), SDL_GamepadAxis(triggers[index].code));
    }

    explicit Pad(SDL_Gamepad* gamepad) : handle(gamepad, SDL_CloseGamepad) {}

    void readButtons() {
        digital = {};
        analog = {};
        flick = {};
        const auto [x, y] = rightStick();
        flickTo(x, y, 0);
        flick.taps = 0;
        for (std::size_t i = 0; i < analog.held.size(); ++i)
            analog.held[i] = !waitForRelease[i] && pressure(i) >= triggerOn;
        for (std::size_t i = 0; i < digital.held.size(); ++i)
            digital.held[i] = SDL_GetGamepadButton(handle.get(), SDL_GamepadButton(buttons[i].code));
    }

    std::array<float, 2> stick() const {
        return {axis(SDL_GetGamepadAxis(handle.get(), SDL_GAMEPAD_AXIS_LEFTX)),
                -axis(SDL_GetGamepadAxis(handle.get(), SDL_GAMEPAD_AXIS_LEFTY))};
    }

    void sampleStick(port::license::Input& input) {
        const auto [x, y] = stick();
        if (waitForCenter) {
            if (std::abs(x) > .33f || std::abs(y) > .33f) return;
            waitForCenter = false;
        }
        // Keep both axes from one device, even when two pads move at once.
        if (x * x + y * y > input.x * input.x + input.y * input.y) {
            input.x = x;
            input.y = y;
        }
    }
};
}  // namespace

struct LiveInput::State {
    bool enabled = SDL_InitSubSystem(SDL_INIT_GAMEPAD);
    bool focused = true;
    Digital<keys> keyboard;
    std::map<SDL_JoystickID, Pad> pads;
    unsigned previous{};

    ~State() {
        pads.clear();
        if (enabled) SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
    }

    void add(SDL_JoystickID id) {
        if (!enabled || pads.contains(id)) return;
        if (auto* device = SDL_OpenGamepad(id)) {
            auto& pad = pads.emplace(id, Pad(device)).first->second;
            if (focused) pad.readButtons();
        }
    }

    unsigned held() const {
        unsigned mask = keyboard.mask();
        for (const auto& [id, pad] : pads) mask |= pad.digital.mask() | pad.analog.mask() | pad.flick.mask();
        return mask;
    }

    void loseFocus() {
        focused = false;
        previous = 0;
        keyboard = {};
        for (auto& [id, pad] : pads) {
            pad.digital = {};
            pad.analog = {};
            pad.flick = {};
        }
    }

    void gainFocus() {
        if (focused) return;
        focused = true;
        for (auto& [id, pad] : pads) {
            const auto [x, y] = pad.stick();
            pad.waitForCenter = std::abs(x) > .33f || std::abs(y) > .33f;
            for (std::size_t i = 0; i < pad.waitForRelease.size(); ++i)
                pad.waitForRelease[i] = pad.pressure(i) > Pad::triggerOff;
            const auto [rx, ry] = pad.rightStick();
            pad.waitForFlickCenter = std::max(std::abs(int(rx)), std::abs(int(ry))) > Pad::triggerOff;
        }
    }
};

LiveInput::LiveInput() : state(std::make_unique<State>()) {
    if (!state->enabled) {
        SDL_LogWarn(SDL_LOG_CATEGORY_INPUT, "Gamepads unavailable: %s", SDL_GetError());
        return;
    }
    int count = 0;
    std::unique_ptr<SDL_JoystickID, decltype(&SDL_free)> ids(SDL_GetGamepads(&count), SDL_free);
    if (ids)
        for (int i = 0; i < count; ++i) state->add(ids.get()[i]);
}

LiveInput::~LiveInput() = default;

void LiveInput::event(const SDL_Event& event) {
    auto& s = *state;
    switch (event.type) {
        case SDL_EVENT_WINDOW_FOCUS_LOST:
        case SDL_EVENT_WILL_ENTER_BACKGROUND:
            s.loseFocus();
            break;
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
        case SDL_EVENT_DID_ENTER_FOREGROUND:
            s.gainFocus();
            break;
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP:
            if (s.focused && !event.key.repeat) {
                const auto key =
                    event.key.key ? event.key.key : SDL_GetKeyFromScancode(event.key.scancode, SDL_KMOD_NONE, true);
                s.keyboard.set(key, event.type == SDL_EVENT_KEY_DOWN, s.held());
            }
            break;
        case SDL_EVENT_GAMEPAD_ADDED:
            s.add(event.gdevice.which);
            break;
        case SDL_EVENT_GAMEPAD_REMOVED:
            s.pads.erase(event.gdevice.which);
            break;
        case SDL_EVENT_GAMEPAD_REMAPPED:
            if (auto it = s.pads.find(event.gdevice.which); s.focused && it != s.pads.end()) it->second.readButtons();
            break;
        case SDL_EVENT_GAMEPAD_AXIS_MOTION:
            if (auto it = s.pads.find(event.gaxis.which); s.focused && it != s.pads.end()) {
                auto& pad = it->second;
                if (event.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHTX || event.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHTY) {
                    const auto [x, y] = pad.rightStick();
                    pad.flickTo(x, y, s.held());
                } else {
                    pad.trigger(event.gaxis.axis, event.gaxis.value, s.held());
                }
            }
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP:
            if (auto it = s.pads.find(event.gbutton.which); s.focused && it != s.pads.end())
                it->second.digital.set(event.gbutton.button, event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN, s.held());
            break;
    }
}

LiveControls LiveInput::tick() {
    auto& s = *state;
    LiveControls result;
    if (!s.focused) return result;
    unsigned taps = s.keyboard.sampleTaps(s.previous);
    for (auto& [id, pad] : s.pads) {
        taps |= pad.digital.sampleTaps(s.previous);
        taps |= pad.analog.sampleTaps(s.previous);
        taps |= pad.flick.sampleTaps(s.previous);
        pad.sampleStick(result.input);
    }
    const unsigned active = (s.held() | taps) & ~(s.previous & taps);
    s.previous = active;
    result.input.confirm = active & confirm;
    result.input.back = active & back;
    result.input.up = active & up;
    result.input.down = active & down;
    result.input.left = active & left;
    result.input.right = active & right;
    result.input.plus = result.plus = active & plus;
    result.input.costumePrev = active & costumePrev;
    result.input.costumeNext = active & costumeNext;
    result.input.brake = active & brake;
    result.input.drift = active & drift;
    result.input.trickUp = active & trickUp;
    result.input.trickDown = active & trickDown;
    result.input.trickLeft = active & trickLeft;
    result.input.trickRight = active & trickRight;
    return result;
}

}  // namespace native
