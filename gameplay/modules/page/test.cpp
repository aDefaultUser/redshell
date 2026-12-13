#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>

#include "page.hpp"

namespace {
using namespace port::page;
void check(bool condition) {
    if (!condition) std::abort();
}

struct Events {
    State& page;
    std::string log;
    void beforeEnter() {
        log += 'A';
        page.direction = 1;
    }
    void transform(float value) { log += value > 0 ? '+' : value < 0 ? '-' : '0'; }
    void enableInput(bool on) { log += on ? 'I' : 'i'; }
    void afterEnter() { log += 'B'; }
    void beforeExit() { log += 'C'; }
    void exitSound(unsigned sound) {
        check(sound == 6);
        log += 'R';
    }
    void afterExit() { log += 'D'; }
    void beforeCalc() {
        log += '(';
        page.phase = Phase::closed;
    }
    void controls() { log += 'c'; }
    void afterCalc() { log += 'p'; }
    void retroAfterCalc() { log += 'r'; }
    void animate() { log += ')'; }
    void poll(bool active) { log += active ? 'a' : 'b'; }
    unsigned sceneState() {
        log += '?';
        return 1;
    }
    void accept() { log += '!'; }
};

struct Control {
    float start, position = 0;
    int events = 0;
    bool enter = false;
    int direction = 0;
    float startFrame() const { return start; }
    void solve(float x) { position = x; }
    void onPageEvent(bool incoming, int dir) {
        ++events;
        enter = incoming;
        direction = dir;
    }
};
}  // namespace
int main() {
    State page{};
    Events events{page, {}};
    struct Lifecycle : Events {
        std::array<Control, 4> group{{{-1}, {0}, {3}, {NAN}}};
        auto& children() { return group; }
        void onInit() {
            check(page.id == 107);
            log += '1';
        }
        void resetControls() { log += '2'; }
        void resetInput() { log += '3'; }
        void onActivate() {
            check(page.phase == Phase::opening);
            log += '4';
        }
        void beginInput() { log += '5'; }
        void onDeactivate() {
            check(page.phase == Phase::closed);
            log += '6';
        }
    } lifecycle{{page, {}}};
    initialize(page, 107, lifecycle);
    check(page.phase == Phase::inactive && page.lastStart == 3);
    activate(page, lifecycle);
    check(lifecycle.log == "12345i2");
    finish(page, lifecycle, false);
    check(page.phase == Phase::active && !page.pending && lifecycle.log == "12345i2A+0IB");
    finish(page, lifecycle, true);
    deactivate(page, lifecycle);
    check(page.phase == Phase::inactive && !page.pending && lifecycle.log == "12345i2A+0IBiC0R-D6");
    lifecycle.log.clear();
    page.activate();
    finish(page, lifecycle, true);
    check(page.phase == Phase::closed && !page.pending && lifecycle.log == "A+0IBiC0R-D");
    page.activate();
    check(process(page, events) && page.phase == Phase::entering && events.log == "A+");
    page.lastStart = 3;
    std::array<Control, 2> group{{{0}, {3}}};
    for (int i = 0; i <= 13; ++i) {
        page.frames.tick();
        animate(page, group);
        check(page.frames.phase == unsigned(i) && page.frames.total == unsigned(i));
        check(page.pending == (i == 13));
        if (i == 1) check(group[0].position == 1 && std::abs(group[1].position - .9f) < .00001f);
    }
    for (auto c : group) check(c.enter && c.direction == 1 && c.events == 1 && c.position == 0);
    check(process(page, events) && page.phase == Phase::active && events.log == "A+0IB");
    page.startReplace(-1, 2);
    check(process(page, events) && page.phase == Phase::leaving && events.log == "A+0IBiC0R");
    for (int i = 0; i <= 15; ++i) {
        page.frames.tick();
        animate(page, group);
        check(page.pending == (i == 15));
    }
    for (auto c : group) check(!c.enter && c.direction == 1 && c.events == 2 && c.position == -1);
    check(process(page, events) && page.phase == Phase::closed && events.log == "A+0IBiC0R-D");
    check(!process(page, events));
    page.pending = 2;
    check(!process(page, events));
    page.skip();
    check(process(page, events) && !page.pending);
    events.log.clear();
    for (int i = -1; i < 8; ++i) calculate(Phase(i), Edition::pal, events);
    check(events.log == "(cp)(cp)(cp)");
    events.log.clear();
    calculate(Phase::active, Edition::retro, events);
    check(events.log == "(cr)");
    events.log.clear();
    for (int i = 0; i < 7; ++i) processInput(Phase(i), events);
    check(events.log == "bba?!b");
    struct Chain : Events {
        void afterEnter() {
            log += 'B';
            page.skip();
        }
        void beforeExit() {
            log += 'C';
            page.skip();
        }
        void beforeEnter() {
            log += 'A';
            page.skip();
        }
    };
    Chain chain{{page, {}}};
    page.activate();
    check(process(page, chain) && page.phase == Phase::closed && chain.log == "A+0IBiC0R-D");
    std::cout << "Page timer, hooks, chained transitions, input and animation checks passed\n";
}
