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
    auto fail = [&](const std::string& message) -> std::optional<ScriptedPress> {
        if (error) *error = message + " in \"" + std::string(spec) + "\" (expected FIRST-LAST:BUTTON[+BUTTON...])";
        return std::nullopt;
    };
    const size_t colon = spec.find(':');
    if (colon == std::string_view::npos) return fail("missing ':'");
    const std::string_view frames = spec.substr(0, colon);
    const size_t dash = frames.find('-');
    const auto first = parse_frame(frames.substr(0, dash));
    const auto last = dash == std::string_view::npos ? first : parse_frame(frames.substr(dash + 1));
    if (!first || !last || *last < *first) return fail("bad frame range");

    ScriptedPress press{*first, *last, 0};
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

uint32_t scripted_buttons(const std::vector<ScriptedPress>& script, uint32_t retrace) {
    uint32_t buttons = 0;
    for (const ScriptedPress& press : script) {
        if (retrace >= press.first && retrace <= press.last) buttons |= press.buttons;
    }
    return buttons;
}

InputState scripted_state(const std::vector<ScriptedPress>& script, uint32_t retrace) {
    InputState state;
    state.buttons = scripted_buttons(script, retrace);
    auto axis = [&state](uint32_t positive, uint32_t negative) {
        return static_cast<float>((state.buttons & positive) != 0) -
               static_cast<float>((state.buttons & negative) != 0);
    };
    state.stick_x = axis(button::kRight, button::kLeft);
    state.stick_y = axis(button::kUp, button::kDown);
    return state;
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
