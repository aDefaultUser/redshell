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

// Local players, each with a GameCube port and a Wii Remote channel of the same number.
inline constexpr uint32_t kMaxPlayers = 4;

// Which controllers the guest sees for each player: a GameCube controller in its port, a
// Wii Remote (held sideways, so the d-pad follows the screen) on its channel, or both.
enum class ControllerMode { GameCube, WiiRemote, Both };
std::optional<ControllerMode> parse_controller_mode(std::string_view name);

// "1" to "4" to a player index from 0.
std::optional<uint32_t> parse_player(std::string_view text);

// "A", "start", "1", ... (case-insensitive) to a button bit.
std::optional<uint32_t> parse_button(std::string_view name);

// Buttons `player` holds from `first` to `last` VI retrace inclusive.
struct ScriptedPress {
    uint32_t first = 0;
    uint32_t last = 0;
    uint32_t buttons = 0;
    uint32_t player = 0;
};
// Parses "[P<player>:]<first>-<last>:<button>[+<button>...]" (or "<frame>:<button>" for
// one frame); without a "P1:" to "P4:" prefix the press is player 1's.
std::optional<ScriptedPress> parse_press(std::string_view spec, std::string* error);
// Buttons the script holds for `player` at `retrace`.
uint32_t scripted_buttons(const std::vector<ScriptedPress>& script, uint32_t retrace, uint32_t player = 0);
// The script's controller for `player` at `retrace`. Like the keyboard's arrow keys,
// scripted directions press the d-pad and push the stick.
InputState scripted_state(const std::vector<ScriptedPress>& script, uint32_t retrace, uint32_t player = 0);
// Live input with a script's presses added. Axis by axis, so a scripted Up does not drop
// live steering.
InputState with_scripted(InputState live, const InputState& scripted);

// Which player each host gamepad controls. A gamepad keeps its player while connected,
// so plugging or unplugging one never moves the others, and gets it back when it
// reconnects unless another gamepad took it meanwhile.
class GamepadSlots {
public:
    // Gamepads go to the lowest player free, those other than `keyboard_player` before
    // the keyboard's (which they then share).
    GamepadSlots(uint32_t players, std::optional<uint32_t> keyboard_player);
    // Assigns gamepad `id`; `key` names the physical device across reconnects. Returns
    // its player, or nullopt when every player already has a gamepad.
    std::optional<uint32_t> connect(uint32_t id, std::string_view key);
    // Frees the gamepad's player and returns it (nullopt if it had none).
    std::optional<uint32_t> disconnect(uint32_t id);
    std::optional<uint32_t> player_of(uint32_t id) const;

private:
    struct Slot {
        std::optional<uint32_t> id;  // the gamepad there now
        std::string key;             // the last gamepad there
    };
    std::vector<Slot> slots_;
    std::optional<uint32_t> keyboard_player_;
};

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
