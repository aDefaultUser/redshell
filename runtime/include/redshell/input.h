#pragma once

// Host controller state reported to the guest through the PAD (GameCube
// controller) and WPAD/KPAD (Wii Remote) HLE, plus scripted presses for
// automated runs.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace redshell {

// Abstract buttons; each controller model maps them onto its own bits.
namespace button {
inline constexpr uint32_t kA = 1u << 0;
inline constexpr uint32_t kB = 1u << 1;
inline constexpr uint32_t kX = 1u << 2;
inline constexpr uint32_t kY = 1u << 3;
inline constexpr uint32_t kStart = 1u << 4;  // GameCube Start, Wii Remote +
inline constexpr uint32_t kMinus = 1u << 5;
inline constexpr uint32_t kHome = 1u << 6;
inline constexpr uint32_t kUp = 1u << 7;
inline constexpr uint32_t kDown = 1u << 8;
inline constexpr uint32_t kLeft = 1u << 9;
inline constexpr uint32_t kRight = 1u << 10;
inline constexpr uint32_t kL = 1u << 11;
inline constexpr uint32_t kR = 1u << 12;
inline constexpr uint32_t kZ = 1u << 13;
inline constexpr uint32_t kOne = 1u << 14;
inline constexpr uint32_t kTwo = 1u << 15;
inline constexpr uint32_t kC = 1u << 16;
}  // namespace button

struct InputState {
    uint32_t buttons = 0;
    float stick_x = 0, stick_y = 0;  // -1..1, right and up positive
    float substick_x = 0, substick_y = 0;
    float trigger_l = 0, trigger_r = 0;  // 0..1
};

// Which controllers the guest sees: a GameCube controller in port 0, a Wii Remote
// (held sideways, so the d-pad follows the screen) on channel 0, or both.
enum class ControllerMode { GameCube, WiiRemote, Both };
std::optional<ControllerMode> parse_controller_mode(std::string_view name);

// "A", "start", "1", ... (case-insensitive) to a button bit.
std::optional<uint32_t> parse_button(std::string_view name);

// Buttons held from `first` to `last` VI retrace inclusive.
struct ScriptedPress {
    uint32_t first = 0;
    uint32_t last = 0;
    uint32_t buttons = 0;
};
// Parses "<first>-<last>:<button>[+<button>...]" (or "<frame>:<button>" for one frame).
std::optional<ScriptedPress> parse_press(std::string_view spec, std::string* error);
// Buttons the script holds at `retrace`.
uint32_t scripted_buttons(const std::vector<ScriptedPress>& script, uint32_t retrace);
// The script's controller at `retrace`. Like the keyboard's arrow keys, scripted
// directions press the d-pad and push the stick.
InputState scripted_state(const std::vector<ScriptedPress>& script, uint32_t retrace);

// Controller bit layouts.
uint16_t gamecube_buttons(const InputState& state);
uint16_t wiimote_buttons(const InputState& state, bool sideways);

// Gravity in KPAD units (|acc| == 1) for a Wii Remote held sideways in a Wii Wheel,
// turned by `steer` from -1 (full left) through 0 (centered) to 1 (full right).
struct Accel {
    float x = 0, y = 0, z = 0;
};
Accel wii_wheel_accel(float steer);

}  // namespace redshell
