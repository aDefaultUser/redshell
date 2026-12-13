#include <cstdlib>
#include <iostream>

#include "opening.hpp"

using namespace port::opening;

void check(bool condition, const char* what) {
    if (!condition) {
        std::cerr << what << '\n';
        std::exit(1);
    }
}

int main() {
    check(resources[0] == resources[1] && resources[3] == "/Boot/Strap/eu/French.szs", "language table");
    check(texture(0, true) == "strapA_16_9_832x456" && texture(1, false) == "strapB_608x456", "aspect and image");
    State state;
    for (unsigned n = 1; n <= 102; ++n) {
        Frame frame{state, 10.f};
        frame.visible.fill(true);
        frame.button = true;
        update(frame);
        check(frame.queried == (n == 101), "first accepted input");
        check((frame.action == Frame::Action::start) == (n == 102), "deferred start");
    }
    state = {};
    for (unsigned n = 1; n <= 2001; ++n) {
        Frame frame{state, 10.f};
        frame.visible.fill(true);
        update(frame);
        check(state.image == (n / 501) % 2 && state.imageFrames == n % 501, "image cadence");
        check((frame.action == Frame::Action::start) == (n > 2000), "strict timeout");
    }
    Frame frame{state, 10.f};
    frame.visible.fill(true);
    frame.shutdown = frame.restart = true;
    update(frame);
    check(frame.action == Frame::Action::shutdown && !frame.queried, "shutdown priority");
    frame.shutdown = false;
    update(frame);
    check(frame.action == Frame::Action::restart && !frame.queried, "restart priority");
    frame.action = Frame::Action::none;
    frame.restart = false;
    frame.busy[1] = true;
    update(frame);
    check(frame.action == Frame::Action::none && frame.queried, "loading changed");
    state = {0xffffffffu, 0xffffffffu};
    update(frame);
    check(!state.totalFrames && !state.imageFrames, "counter wrap");

    Inputs samples{};
    samples.remotes[0] = {0, 0xfd, 1, 0, 1};
    samples.remotes[1] = {0, 0, 1, 0, 0x8000, 2, 0x800};
    samples.remotes[2] = {0, 0, 1, 0, 1, 2, 1};
    auto result = poll(samples);
    check(result.signal == Signal::button && result.channelsRead == 3, "remote priority");
    samples.edition = Edition::retro;
    result = poll(samples);
    check(result.signal == Signal::extension && result.controller(samples.pads, 2) == 0x313, "classic identity");
    samples.remotes[2].error = -1;
    samples.pads = {{{-1, 0}, {2, 0}, {0, 1}, {0, 0x100}}};
    result = poll(samples);
    check(result.accepted() && result.resetMask == 0x80000000, "reset mask");
    check(result.controller(samples.pads, 0) == 0x324, "first pad held");
    check(!poll(samples).accepted(), "edge latch");
    samples.pads[2].buttons = 3;
    check(poll(samples).accepted(), "new button on held pad");

    auto quad = picture({640, 480}, true, 1);
    check(quad.corners[2].x == 640 && quad.corners[2].y == 480 && quad.image == 1, "quad extent");
    check(quad.corners[1].u == 1 && quad.corners[1].v == 0, "texture coordinates");
    std::cout << "Opening sequence tests passed\n";
}
