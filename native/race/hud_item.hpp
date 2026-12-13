#pragma once

// The first player's item window: CtrlRaceItemWindow_calcSelf (0x807EEF64) after the
// CtrlRaceBase slide (0x807EC3E0) that it runs first. It reads the item holder after the
// item manager's update of the same tick.

#include <array>
#include <optional>

#include "race_items.hpp"

namespace native::race {

struct ItemWindow {
    static constexpr unsigned slideSteps = 20;  // 0.05 of the slide each tick
    // Slides in while the player spins or holds an item, away once both end.
    enum class Slide { leaving, hidden, entering, shown };
    Slide slide{Slide::hidden};
    unsigned step{};  // Slide-in progress: 0 offscreen, slideSteps in place

    // Pane state, which persists across ticks as in the layout. item_next shows the held item
    // or the incoming reel icon in item_next_null, item_curr the outgoing one in
    // item_curr_null below. Item::none keeps the layout's placeholder texture.
    std::optional<float> reel;  // the roulette accumulator on the last spinning tick
    bool below{true};           // item_curr_null visible
    Item next{Item::none}, previous{Item::none};
    int nextCount{-1};                     // -1 for reel icons
    std::array<float, 2> nextScale{1, 1};  // item_next
    std::optional<std::array<int, 4>> nextLow;  // item_next TEV color 0
    std::optional<int> shade;  // RGB of TEV color 1 on item_curr and hilight_curr

    // The item set in item_next with its count, and the pop it starts.
    Item held{Item::none};
    unsigned count{}, pop{};

    // Once per tick. started: the race HUD has begun its countdown slide.
    void update(const HeldItemView& player, bool started);
};

// The item.brlyt picture for an item (0x80860AF0). Only triple mushrooms show a count, and
// a reel icon passes -1. Null for none.
const char* itemPicture(Item item, int count);

}  // namespace native::race
