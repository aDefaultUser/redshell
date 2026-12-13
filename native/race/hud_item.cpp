#include "hud_item.hpp"

namespace native::race {

const char* itemPicture(Item item, int count) {
    static constexpr std::array<const char*, itemKinds> pictures{
        "kame_green", "kame_red", "banana",     "dummybox",   "kinoko", "kinoko_3",     "bomb_hei",
        "kame_wing",  "thunder",  "star",       "GoldenKinoko", "kinoko_big", "gesso", "pow",
        "thunder_c",  "killer",   "kame_green_3", "kame_red_3",   "banana_3"};
    if (item == Item::tripleMushroom && count >= 1 && count <= 3) {
        static constexpr const char* left[]{"kinoko", "kinoko_2", "kinoko_3"};
        return left[count - 1];
    }
    return unsigned(item) < pictures.size() ? pictures[unsigned(item)] : nullptr;
}

void ItemWindow::update(const HeldItemView& player, bool started) {
    // The slide (vf_48 and vf_4c) ignores the item holder's other slot, which this port leaves
    // empty, and the finish and spectator conditions.
    const bool spinning = player.shown != Item::none;
    if (!spinning && player.item == Item::none) {
        if (slide == Slide::shown) slide = Slide::leaving;
    } else if (started && slide != Slide::shown) {
        slide = Slide::entering;
    }
    switch (slide) {
        case Slide::leaving:
            if (--step == 0) slide = Slide::hidden;
            break;
        case Slide::hidden: step = 0; break;
        case Slide::entering:
            if (++step == slideSteps) slide = Slide::shown;
            break;
        case Slide::shown: step = slideSteps; break;
    }

    if (spinning) {
        // A quarter turn per reel step: the incoming icon turns down from above and brightens
        // while the outgoing one turns away below and darkens.
        reel = player.reel;
        const int light = int(255.f * (1.f - player.reel));
        nextLow = {light, light, light, light};
        shade = light;
        below = true;
        if (itemPicture(player.previous, -1)) previous = player.previous;
        if (itemPicture(player.shown, -1)) next = player.shown, nextCount = -1;
        nextScale = {1, 1};
        return;
    }
    if (pop <= 8) {
        // The held icon widens and brightens for eight ticks, peaking on the fourth.
        const float scale = float(1.0 - 2.0 * pop * (double(pop) - 8) / double(1.5f * 64.f));
        const float grow = scale - 1.f;
        nextScale = {scale + .5f * grow, scale};
        const int low = int(255.f * (2.f * grow));
        nextLow = {low, low, low, 0};
        ++pop;
    }
    // A used up item leaves its icon in place. The golden mushroom's hold on the pop while
    // its window runs is not reproduced.
    if (player.item == Item::none) {
        held = Item::none;
        return;
    }
    if (player.item == held && player.count == count) return;
    if (itemPicture(player.item, int(player.count))) {
        below = false;
        next = player.item;
        nextCount = int(player.count);
        pop = 0;
    }
    held = player.item;
    count = player.count;
}

}  // namespace native::race
