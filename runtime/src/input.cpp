#include "redshell/input.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <numbers>

namespace redshell {
namespace {

std::string lower(std::string_view text) {
    std::string out(text);
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

std::optional<uint32_t> parse_frame(std::string_view text) {
    uint32_t value = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (ec != std::errc() || end != text.data() + text.size() || text.empty()) return std::nullopt;
    return value;
}

// How Mario Kart Wii reads a Wii Wheel from KPAD's gravity vector g:
// - Steering (fn_80746C64): the angle of normalize(-g.z, (g.x - g.y) / sqrt 2) from
//   (0, 1), positive right, over a full lock of 50 degrees. Turning further widens the
//   full lock for a while, so a full press stops exactly there.
// - Pitch (fn_8071D43C, fn_8071C224): atan2(g.y, g.x) in degrees from a -20 degree
//   center, which reaches the stick's y axis once more than 30 degrees off.
// The wheel therefore leans toward -z/+z to steer right/left, pitched at that center so
// the y axis stays neutral (and the game's pitch recalibration keeps averaging -20).
constexpr float kWheelPitchDegrees = -20.0f;
constexpr float kWheelFullLockDegrees = 50.0f;

}  // namespace

std::optional<ControllerMode> parse_controller_mode(std::string_view name) {
    const std::string n = lower(name);
    if (n == "gc" || n == "gamecube") return ControllerMode::GameCube;
    if (n == "wiimote" || n == "wii") return ControllerMode::WiiRemote;
    if (n == "both") return ControllerMode::Both;
    return std::nullopt;
}

std::optional<uint32_t> parse_player(std::string_view text) {
    const auto number = parse_frame(text);
    if (!number || *number < 1 || *number > kMaxPlayers) return std::nullopt;
    return *number - 1;
}

std::optional<uint32_t> parse_button(std::string_view name) {
    static constexpr struct {
        const char* name;
        uint32_t bit;
    } kNames[] = {
        {"a", button::kA},         {"b", button::kB},       {"x", button::kX},       {"y", button::kY},
        {"start", button::kStart}, {"plus", button::kStart}, {"+", button::kStart},   {"minus", button::kMinus},
        {"-", button::kMinus},     {"home", button::kHome}, {"up", button::kUp},     {"down", button::kDown},
        {"left", button::kLeft},   {"right", button::kRight}, {"l", button::kL},     {"r", button::kR},
        {"z", button::kZ},         {"1", button::kOne},     {"one", button::kOne},   {"2", button::kTwo},
        {"two", button::kTwo},     {"c", button::kC},
    };
    const std::string n = lower(name);
    for (const auto& entry : kNames) {
        if (n == entry.name) return entry.bit;
    }
    return std::nullopt;
}

std::optional<ScriptedPress> parse_press(std::string_view spec, std::string* error) {
    const std::string_view full = spec;  // `spec` loses its player prefix below
    auto fail = [&](const std::string& message) -> std::optional<ScriptedPress> {
        if (error) {
            *error = message + " in \"" + std::string(full) + "\" (expected [P1-4:]FIRST-LAST:BUTTON[+BUTTON...])";
        }
        return std::nullopt;
    };
    uint32_t player = 0;
    if (!spec.empty() && (spec[0] == 'p' || spec[0] == 'P')) {
        const size_t colon = spec.find(':');
        const auto parsed = colon == std::string_view::npos ? std::nullopt : parse_player(spec.substr(1, colon - 1));
        if (!parsed) return fail("bad player");
        player = *parsed;
        spec.remove_prefix(colon + 1);
    }
    const size_t colon = spec.find(':');
    if (colon == std::string_view::npos) return fail("missing ':'");
    const std::string_view frames = spec.substr(0, colon);
    const size_t dash = frames.find('-');
    const auto first = parse_frame(frames.substr(0, dash));
    const auto last = dash == std::string_view::npos ? first : parse_frame(frames.substr(dash + 1));
    if (!first || !last || *last < *first) return fail("bad frame range");

    ScriptedPress press{*first, *last, 0, player};
    std::string_view names = spec.substr(colon + 1);
    while (!names.empty()) {
        // '+' separates buttons, but "+" alone (or a trailing "+") names the plus button.
        size_t plus = names.find('+', 1);
        const std::string_view name = names.substr(0, plus);
        const auto bit = parse_button(name);
        if (!bit) return fail("unknown button \"" + std::string(name) + "\"");
        press.buttons |= *bit;
        names = plus == std::string_view::npos ? std::string_view{} : names.substr(plus + 1);
        // A '+' with nothing after it is the plus button itself: "a+" is A and plus.
        if (plus != std::string_view::npos && names.empty()) names = "+";
    }
    if (press.buttons == 0) return fail("no button");
    return press;
}

uint32_t scripted_buttons(const std::vector<ScriptedPress>& script, uint32_t retrace, uint32_t player) {
    uint32_t buttons = 0;
    for (const ScriptedPress& press : script) {
        if (press.player == player && retrace >= press.first && retrace <= press.last) buttons |= press.buttons;
    }
    return buttons;
}

InputState scripted_state(const std::vector<ScriptedPress>& script, uint32_t retrace, uint32_t player) {
    InputState state;
    state.buttons = scripted_buttons(script, retrace, player);
    auto axis = [&state](uint32_t positive, uint32_t negative) {
        return static_cast<float>((state.buttons & positive) != 0) -
               static_cast<float>((state.buttons & negative) != 0);
    };
    state.stick_x = axis(button::kRight, button::kLeft);
    state.stick_y = axis(button::kUp, button::kDown);
    return state;
}

InputState with_scripted(InputState live, const InputState& scripted) {
    live.buttons |= scripted.buttons;
    if (scripted.stick_x != 0) live.stick_x = scripted.stick_x;
    if (scripted.stick_y != 0) live.stick_y = scripted.stick_y;
    return live;
}

GamepadSlots::GamepadSlots(uint32_t players, std::optional<uint32_t> keyboard_player)
    : slots_(std::clamp(players, 1u, kMaxPlayers)), keyboard_player_(keyboard_player) {}

std::optional<uint32_t> GamepadSlots::connect(uint32_t id, std::string_view key) {
    if (const auto player = player_of(id)) return player;
    const auto take = [&](auto&& wanted) -> std::optional<uint32_t> {
        for (uint32_t i = 0; i < slots_.size(); ++i) {
            if (slots_[i].id || !wanted(i)) continue;
            slots_[i] = {id, std::string(key)};
            return i;
        }
        return std::nullopt;
    };
    const auto own = [this](uint32_t i) { return i != keyboard_player_; };
    const auto unused = [this](uint32_t i) { return slots_[i].key.empty(); };
    // Back where it was; then a player no gamepad has had, so one that is away for a
    // moment finds its player free; then an absent gamepad's. The keyboard's player
    // comes last each time.
    if (auto player = take([&](uint32_t i) { return !key.empty() && slots_[i].key == key; })) return player;
    if (auto player = take([&](uint32_t i) { return own(i) && unused(i); })) return player;
    if (auto player = take(unused)) return player;
    if (auto player = take(own)) return player;
    return take([](uint32_t) { return true; });
}

std::optional<uint32_t> GamepadSlots::disconnect(uint32_t id) {
    const auto player = player_of(id);
    if (player) slots_[*player].id.reset();
    return player;
}

std::optional<uint32_t> GamepadSlots::player_of(uint32_t id) const {
    for (uint32_t i = 0; i < slots_.size(); ++i) {
        if (slots_[i].id == id) return i;
    }
    return std::nullopt;
}

uint16_t gamecube_buttons(const InputState& state) {
    static constexpr struct {
        uint32_t from;
        uint16_t to;
    } kMap[] = {
        {button::kLeft, 0x0001}, {button::kRight, 0x0002}, {button::kDown, 0x0004}, {button::kUp, 0x0008},
        {button::kZ, 0x0010},    {button::kR, 0x0020},     {button::kL, 0x0040},    {button::kA, 0x0100},
        {button::kB, 0x0200},    {button::kX, 0x0400},     {button::kY, 0x0800},    {button::kStart, 0x1000},
    };
    uint16_t bits = 0;
    for (const auto& m : kMap) {
        if (state.buttons & m.from) bits |= m.to;
    }
    return bits;
}

uint16_t wiimote_buttons(const InputState& state, bool sideways) {
    // Held sideways (d-pad on the left), the physical d-pad is rotated a quarter turn.
    const uint16_t left = 0x0001, right = 0x0002, down = 0x0004, up = 0x0008;
    const struct {
        uint32_t from;
        uint16_t to;
    } kMap[] = {
        {button::kLeft, sideways ? up : left},    {button::kRight, sideways ? down : right},
        {button::kDown, sideways ? left : down},  {button::kUp, sideways ? right : up},
        {button::kStart, 0x0010},                 {button::kTwo, 0x0100},
        {button::kOne, 0x0200},                   {button::kB, 0x0400},
        {button::kA, 0x0800},                     {button::kMinus, 0x1000},
        {button::kHome, 0x8000},
    };
    uint16_t bits = 0;
    for (const auto& m : kMap) {
        if (state.buttons & m.from) bits |= m.to;
    }
    return bits;
}

Accel wii_wheel_accel(float steer) {
    constexpr float kRadiansPerDegree = std::numbers::pi_v<float> / 180.0f;
    const float pitch = kWheelPitchDegrees * kRadiansPerDegree;
    if (std::isnan(steer)) steer = 0.0f;
    const float turn = std::clamp(steer, -1.0f, 1.0f) * kWheelFullLockDegrees * kRadiansPerDegree;
    // Lean the wheel so the game's steering angle, read in its skewed plane, is `turn`.
    const float lean =
        std::atan(std::tan(turn) * (std::cos(pitch) - std::sin(pitch)) / std::numbers::sqrt2_v<float>);
    return {std::cos(lean) * std::cos(pitch), std::cos(lean) * std::sin(pitch), -std::sin(lean)};
}

}  // namespace redshell
