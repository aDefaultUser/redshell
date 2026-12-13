#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

namespace port::opening {

// Values are indexed by the regional language setting and the display aspect.
inline constexpr std::array<std::string_view, 7> resources{
    "/Boot/Strap/eu/English.szs", "/Boot/Strap/eu/English.szs",    "/Boot/Strap/eu/German.szs",
    "/Boot/Strap/eu/French.szs",  "/Boot/Strap/eu/Spanish_EU.szs", "/Boot/Strap/eu/Italian.szs",
    "/Boot/Strap/eu/Dutch.szs"};
inline constexpr std::array<std::string_view, 4> textures{"strapA_16_9_832x456", "strapA_608x456",
                                                          "strapB_16_9_832x456", "strapB_608x456"};

constexpr std::string_view texture(unsigned image, bool wide) { return textures.at(2 * image + !wide); }

enum class Edition { pal, retro };
enum class Signal : std::uint8_t { none, button, extension };

struct Remote {
    int probe{};
    std::uint32_t type{};
    int samples{};
    std::int8_t error{};
    std::uint32_t pressed{};
    std::uint8_t extension{};
    std::uint32_t extensionPressed{};

    constexpr bool available() const { return probe == 0 && type != 0xfd; }
    constexpr Signal signal(Edition edition) const {
        if (!available() || samples <= 0 || error) return Signal::none;
        if (extension == 2 && (extensionPressed & ~0x800u))
            return edition == Edition::retro ? Signal::extension : Signal::button;
        return pressed & ~0x8000u ? Signal::button : Signal::none;
    }
};

struct Pad {
    std::int8_t error{};
    std::uint16_t buttons{};
};

struct Selection {
    Signal signal{};
    unsigned channelsRead{};
    std::uint32_t resetMask{};

    constexpr bool accepted() const { return signal != Signal::none; }

    // The mod consults the button buffer even after a remote stopped the search.
    constexpr std::optional<std::uint16_t> controller(const std::array<Pad, 4>& buffer, std::uint8_t extension) const {
        if (!accepted()) return {};
        if (signal == Signal::extension) return (channelsRead << 8) + 17 + extension;
        for (unsigned i = 0; i < buffer.size(); ++i)
            if (buffer[i].buttons) return ((i + 1) << 8) + 36;
        return (channelsRead << 8) + 36;
    }
};

struct Inputs {
    std::array<Remote, 4> remotes{};
    std::array<Pad, 4> pads{};
    std::array<std::uint16_t, 4> previous{255, 255, 255, 255};
    Edition edition{};

    constexpr Remote remote(unsigned channel) const { return remotes[channel]; }
    constexpr void readPads() const {}
    constexpr Pad pad(unsigned slot) const { return pads[slot]; }
    constexpr std::uint16_t held(unsigned slot) const { return previous[slot]; }
    constexpr void remember(unsigned slot, std::uint16_t buttons) { previous[slot] = buttons; }
    constexpr std::uint32_t resetBit(unsigned slot) const { return 0x80000000u >> slot; }
};

template <class Devices>
constexpr Selection poll(Devices& devices) {
    Selection result;
    while (result.channelsRead < 4) {
        auto sample = devices.remote(result.channelsRead++);
        result.signal = sample.signal(devices.edition);
        if (result.accepted()) return result;
    }

    // All four histories advance, even when the first port had a new press.
    devices.readPads();
    for (unsigned i = 0; i < 4; ++i) {
        const auto pad = devices.pad(i);
        if (pad.error) {
            if (pad.error == -1) result.resetMask |= devices.resetBit(i);
            devices.remember(i, 255);
        } else {
            const auto pressed = pad.buttons & ~devices.held(i);
            devices.remember(i, pad.buttons);
            if (pressed) result.signal = Signal::button;
        }
    }
    return result;
}

enum class Timer { image, timeout, input };
enum class Check { initial, transition };

constexpr float threshold(Timer timer) {
    switch (timer) {
        case Timer::image:
            return 5000;
        case Timer::timeout:
            return 20000;
        case Timer::input:
            return 1000;
    }
    return 0;
}

constexpr float milliseconds(std::uint32_t frames, float period) { return static_cast<float>(frames) * period; }

struct State {
    std::uint32_t totalFrames{}, imageFrames{}, image{};
    bool accepted{};

    constexpr void advance() {
        ++totalFrames;
        ++imageFrames;
    }
    constexpr void alternate() {
        imageFrames = 0;
        image = (image + 1) & 1;
    }
};

struct Frame {
    State& state;
    float framePeriod{};
    bool shutdown{}, restart{};
    bool sceneChangePending{}, skip{}, button{};
    std::array<bool, 2> visible{}, busy{};

    enum class Action { none, shutdown, restart, start };
    Action action{};
    bool queried{};

    constexpr void advance() {
        action = Action::none;
        queried = false;
        state.advance();
    }
    constexpr bool fadedIn(Check check) const { return visible[static_cast<unsigned>(check)]; }
    constexpr bool expired(Timer timer) const {
        auto frames = timer == Timer::image ? state.imageFrames : state.totalFrames;
        return milliseconds(frames, framePeriod) > threshold(timer);
    }
    constexpr void alternate() { state.alternate(); }
    constexpr bool shutdownRequested() const { return shutdown; }
    constexpr bool restartRequested() const { return restart; }
    constexpr void shutDown() { action = Action::shutdown; }
    constexpr void reboot() { action = Action::restart; }
    constexpr bool loading(Check check) const { return busy[static_cast<unsigned>(check)]; }
    constexpr bool idle() const { return !sceneChangePending; }
    constexpr bool accepted() const { return state.accepted; }
    constexpr bool skipRequested() const { return skip; }
    constexpr void start() { action = Action::start; }
    constexpr void readInput() {
        queried = true;
        state.accepted = button;
    }
};

// The second fade and load checks can see a different state. A button read
// after the transition test can only trigger that transition on a later frame.
template <class Scene>
constexpr void update(Scene& scene) {
    scene.advance();
    if (scene.fadedIn(Check::initial) && scene.expired(Timer::image)) scene.alternate();
    if (scene.shutdownRequested()) return scene.shutDown();
    if (scene.restartRequested()) return scene.reboot();
    if (scene.loading(Check::initial)) return;
    if (scene.fadedIn(Check::transition) && scene.idle() && !scene.loading(Check::transition) &&
        (scene.expired(Timer::timeout) || scene.accepted() || scene.skipRequested()))
        scene.start();
    if (!scene.accepted() && scene.expired(Timer::input)) scene.readInput();
}

struct Size {
    std::uint16_t width, height;
};
struct Corner {
    float x, y;
    std::uint8_t u, v;
};
struct Picture {
    bool textured;
    std::uint32_t image;
    std::array<Corner, 4> corners;
};

constexpr Picture picture(Size output, bool textured, std::uint32_t image) {
    const auto w = static_cast<float>(output.width), h = static_cast<float>(output.height);
    return {textured, image, {{{0, 0, 0, 0}, {w, 0, 1, 0}, {w, h, 1, 1}, {0, h, 0, 1}}}};
}

template <class Canvas>
void draw(Canvas& canvas) {
    canvas.orthographic(608, 456);
    const Size bounds = canvas.viewport();
    canvas.scissor(bounds);
    canvas.prepareQuad();
    const bool textured = canvas.hasImage();
    if (textured)
        canvas.prepareTexture();
    else
        canvas.prepareBlack();
    const auto quad = picture(bounds, textured, textured ? canvas.imageIndex() : 0);
    if (textured) canvas.selectImage(quad.image);
    canvas.begin(textured);
    for (const auto& vertex : quad.corners) canvas.corner(vertex, textured);
}

}  // namespace port::opening
