#include "cpu_items.hpp"

#include <algorithm>

namespace native::race::cpu {
namespace {

using enum Item;

// 0x808CA870 to 0x808CA87B.
constexpr int repeatDelay = 80, useDelay = 200;
constexpr int fullSetBase = 120, fullSetRange = 120, attachedBase = 40, attachedRange = 160;

bool triple(Item item) { return item == tripleGreen || item == tripleRed || item == tripleBanana; }
bool repeating(Item item) { return item == tripleMushroom || item == goldenMushroom; }

}  // namespace

ItemCommand ItemControl::update(const ItemHolderView& holder, const ItemSituation& situation, Random& random) {
    ItemCommand command;
    act = false;
    if (pending != State::none) {
        if (state == State::mushroom) shortcutFlag = false;  // 0x807350D0, the mushroom exit
        state = pending;
        pending = State::none;
        enter(holder, situation, random);
    }
    // The handler's own gate (0x80744C1C) and the scene's item activity.
    const bool eligible = holder.usable && !situation.correcting;
    const bool attached = holder.trailing != none;
    switch (state) {
        case State::none:
        case State::idle:
            idle(holder, situation, command, random);
            break;
        case State::attached:  // 0x80734B40, 0x80734064
            if (!attached) {
                pending = State::idle;
                break;
            }
            if (eligible) {
                direction = 0;
                --delay;
                if (situation.threat)
                    act = true, direction = 2;
                else if (delay < 0)
                    act = true, direction = decide(holder, situation, true, random);
            }
            finish(command, State::attached);
            break;
        case State::use:  // 0x80734C74
            if (holder.held != none && eligible) {
                --delay;
                if (!situation.threat) {
                    if (delay < 0) act = true, direction = decide(holder, situation, false, random);
                } else if (holder.held < mushroom || holder.held == bomb) {
                    act = true, direction = 2;
                }
            }
            if (holder.held == none)
                pending = State::idle;
            else
                finish(command, State::idle);
            break;
        case State::mushroom:  // 0x80734EE4
            if (holder.held != none && eligible) {
                if (!situation.pauseCountdown && --delay < 0) act = true;
                if (situation.useHere && shortcutFlag) act = true;  // 0x8073EBF8
                if (act && repeating(holder.held)) delay = repeatDelay;
            }
            if (holder.held == none) {
                pending = State::idle;
            } else if (act) {
                command.press = true;
                if (!repeating(holder.held)) pending = State::idle;
            }
            break;
        case State::forward:  // 0x807342F8
            directional(holder, command, 1);
            break;
        case State::backward:  // 0x80734400
            directional(holder, command, -1);
            break;
        case State::hold:  // 0x807350E4
            // With an item in the inventory, decide now and leave for the chosen direction. The
            // button stays pressed every update until then.
            if (holder.held != none && eligible) act = true, direction = decide(holder, situation, false, random);
            command.press = true;
            if (act) pending = direction == 0 ? State::idle : direction == 1 ? State::forward : State::backward;
            break;
    }
    return command;
}

void ItemControl::enter(const ItemHolderView& holder, const ItemSituation& situation, Random& random) {
    switch (state) {
        case State::none:
        case State::hold:  // 0x807350E0 does nothing
            break;
        case State::idle:      // 0x80734A4C
        case State::forward:   // 0x807342EC
        case State::backward:  // 0x807343F4
            counter = 0;
            break;
        case State::attached:  // 0x80734A70
            delay = holder.trailing != none && holder.attached == 3 ? fullSetBase + int(random.below(fullSetRange))
                                                                     : attachedBase + int(random.below(attachedRange));
            break;
        case State::use:  // 0x80734C34
            delay = int(random.below(useDelay));
            break;
        case State::mushroom: {  // 0x80734E0C
            delay = int(random.below(useDelay));
            // 0x8073BA78 right after the delay. Mode 1 draws whatever is held; the flag is only
            // written with an item, and a golden mushroom always clears it.
            bool shortcut = situation.shortcutMode == 2;
            if (situation.shortcutMode == 1) shortcut = random.below(100) < 50;
            if (holder.held != none) shortcutFlag = shortcut && holder.held != goldenMushroom;
            break;
        }
    }
}

void ItemControl::idle(const ItemHolderView& holder, const ItemSituation& situation, ItemCommand& command,
                       Random& random) {
    // 0x80733E24. A roulette press alternates from the update after the pickup; a held triple
    // presses every third update to attach the set.
    const Item held = holder.held;
    if (holder.trailing != none) {
        pending = State::attached;
    } else if (held == none) {
        if (holder.spinning) {
            if (counter == 0)
                command.press = true, counter = 1;
            else if (counter == 1)
                counter = 0;
        }
    } else if (triple(held)) {
        if (counter == 0)
            command.press = true, counter = 1;
        else
            counter = counter == 1 ? 2 : 0;
    } else if (held == mushroom || held == tripleMushroom || held == goldenMushroom) {
        pending = State::mushroom;
    } else if ((held == greenShell || held == banana) && situation.frontGroup &&
               [&] {
                   // 0x807346C4: in the front group one draw below 100 in every CPU mode, held
                   // below 25 in mode 1 and 60 in mode 2, never in mode 0.
                   const unsigned roll = random.below(100);
                   return situation.cpuMode == 1 ? roll < 25 : situation.cpuMode == 2 && roll < 60;
               }()) {
        command.press = true;
        pending = State::hold;
    } else {
        pending = State::use;
    }
}

void ItemControl::directional(const ItemHolderView& holder, ItemCommand& command, int aim) {
    command.aim = aim;
    if (counter == 0)
        command.press = true, counter = 1;
    else if (counter == 1)
        counter = 2;
    else
        pending = holder.trailing != none ? State::attached : State::idle;
}

int ItemControl::decide(const ItemHolderView& holder, const ItemSituation& situation, bool attached,
                        Random& random) const {
    if (situation.place == 1) return 2;
    if (situation.place == situation.racers) return 1;
    const unsigned roll = random.below(100);
    if ((attached ? holder.trailing : holder.held) == redShell || situation.cpuMode == 0) return 0;
    const unsigned humans = unsigned(std::min<std::size_t>(situation.humans.size(), 4));
    int side = 0;
    if (humans > 0) {
        unsigned at = random.below(humans);
        for (unsigned k = 0; k < humans && !side; ++k, at = (at + 1) % humans) {
            const int ahead = int(situation.place) - int(situation.humans[at]);
            side = ahead == 1 ? 1 : ahead == -1 ? 2 : 0;
        }
    }
    return side && roll >= (situation.cpuMode == 1 ? 80u : 20u) ? side : 0;
}

void ItemControl::finish(ItemCommand& command, State afterPress) {
    if (!act) return;
    if (direction == 0) {
        command.press = true;
        pending = afterPress;
    } else {
        pending = direction == 1 ? State::forward : State::backward;
    }
}

}  // namespace native::race::cpu
