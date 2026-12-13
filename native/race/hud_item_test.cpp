// Item window checks from item window captures of a recorded Grand Prix drive.
#include <cmath>
#include <cstdio>
#include <string>

#include "hud_item.hpp"

using namespace native::race;

namespace {

int failures = 0;
void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        std::printf("FAIL %s\n", what.c_str());
    }
}

// Time trial: three mushrooms from the start, the countdown slide from tick 100 and uses at
// 200, 240 and 390. Ticks count from the first update.
void trial() {
    ItemWindow window;
    HeldItemView held{Item::tripleMushroom, 3};
    // After a use the icon changes at once, then pops over offsets 1 to 9.
    constexpr float widths[]{1, 1.21875f, 1.375f, 1.46875f, 1.5f, 1.46875f, 1.375f, 1.21875f, 1};
    constexpr int lows[]{0, 74, 127, 159, 170, 159, 127, 74, 0};
    for (unsigned tick = 0; tick < 420; ++tick) {
        if (tick == 200 || tick == 240 || tick == 390) held = --held.count ? held : HeldItemView{};
        window.update(held, tick >= 100);
        const std::string at = " at " + std::to_string(tick);
        const unsigned step = tick < 100 ? 0 : tick < 390 ? std::min(tick - 99, 20u) : tick < 409 ? 409 - tick : 0;
        check(window.step == step, "trial slide" + at);
        check(!window.below && window.next == Item::tripleMushroom, "trial icon" + at);
        const int count = tick < 200 ? 3 : tick < 240 ? 2 : 1;
        check(window.nextCount == count, "trial count" + at);
        for (unsigned use : {200u, 240u}) {
            if (tick == use) check(window.nextScale[0] == 1 && (*window.nextLow)[0] == 0, "trial icon before pop" + at);
            if (tick <= use || tick > use + 9) continue;
            const unsigned offset = tick - use;
            check(std::fabs(window.nextScale[0] - widths[offset - 1]) < 1e-6f, "trial pop width" + at);
            check(*window.nextLow == std::array{lows[offset - 1], lows[offset - 1], lows[offset - 1], 0}, "trial pop color" + at);
        }
    }
    check(window.slide == ItemWindow::Slide::hidden, "trial hidden after the last use");
    check(std::string(itemPicture(Item::tripleMushroom, 2)) == "kinoko_2" &&
              std::string(itemPicture(Item::tripleMushroom, -1)) == "kinoko_3" &&
              std::string(itemPicture(Item::bulletBill, 1)) == "killer" && !itemPicture(Item::none, 0),
          "item pictures");
}

// Grand Prix: offscreen while empty, in with the reel, the award pops, away after the use.
void grandPrix() {
    ItemWindow window;
    for (unsigned tick = 0; tick < 50; ++tick) window.update({}, true);
    check(window.slide == ItemWindow::Slide::hidden && window.below && !window.reel, "empty window offscreen");
    window.update({.item = Item::none, .count = 0, .shown = Item::banana, .previous = Item::star, .reel = .0662500262f}, true);
    check(window.step == 1 && window.reel == .0662500262f && window.below, "reel slides in");
    check(window.next == Item::banana && window.nextCount == -1 && window.previous == Item::star, "reel icons");
    check(*window.nextLow == std::array{238, 238, 238, 238} && window.shade == 238, "reel shading");
    for (unsigned tick = 0; tick < 30; ++tick)
        window.update({.item = Item::none, .count = 0, .shown = Item::mushroom, .previous = Item::banana, .reel = .99f}, true);
    check(window.slide == ItemWindow::Slide::shown, "reel in place");
    window.update({Item::mushroom, 1}, true);
    check(!window.below && window.next == Item::mushroom && window.nextCount == 1, "award icon");
    check((*window.nextLow)[0] == 2 && window.nextScale[0] == 1, "award keeps the last reel shade for a tick");
    window.update({Item::mushroom, 1}, true);
    check(*window.nextLow == std::array{0, 0, 0, 0}, "award pop starts");
    for (unsigned tick = 0; tick < 20; ++tick) window.update({Item::mushroom, 1}, true);
    window.update({}, true);
    check(window.slide == ItemWindow::Slide::leaving && window.step == 19 && window.next == Item::mushroom,
          "used item leaves with its icon");
    window.update({Item::banana, 1}, true);
    check(window.slide == ItemWindow::Slide::shown && window.step == 20, "a new item turns the slide around");
}

}  // namespace

int main() {
    trial();
    grandPrix();
    if (failures) return 1;
    std::printf("item window checks passed\n");
}
