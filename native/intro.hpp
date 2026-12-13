#pragma once

#include "display/display.hpp"
#include "opening/opening.hpp"

namespace native {

struct DisplayFrame {
    unsigned image = 0;
    std::uint8_t blackAlpha = 255;
};

class Intro {
public:
    explicit Intro(port::opening::Edition version) {
        devices.edition = version;
        fade.duration = 20;
        fade.begin(port::display::Fade::in);
    }

    // The display consumes the previous submission. Drawing also precedes the
    // scene update, so a press can first affect a later display interval.
    DisplayFrame advance(bool confirm) {
        const auto current = submitted;
        submitted = {scene.image, fade.alpha};
        Update frame{{scene, 1000.f / 59.94f}, devices};
        frame.visible.fill(fade.state == port::display::Fade::clear);
        devices.pads[0].buttons = confirm ? 0x100 : 0;
        port::opening::update(frame);
        if (frame.action == port::opening::Frame::Action::start)
            fade.begin(port::display::Fade::out);
        fade.advance();
        return current;
    }

    bool finished() const { return fade.state == port::display::Fade::opaque; }

private:
    struct Update : port::opening::Frame {
        port::opening::Inputs& devices;
        void readInput() { state.accepted = port::opening::poll(devices).accepted(); }
    };
    port::opening::State scene;
    port::opening::Inputs devices;
    port::display::Fader fade;
    DisplayFrame submitted;
};

} // namespace native
