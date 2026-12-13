#pragma once

// Offline CPU item strategy: the item handler of each CPU (constructed at 0x807333C8, states
// 0x80733E18 to 0x80734EE4), checked against recorded CPU item use. It only decides
// the CPU's item button and aim from its item holder and place. Using, throwing, dragging and
// hitting items belong to the item world (RaceItems and its successors).
//
// One update per CPU AI update from the first ordinary input, after that CPU's route advance.
// A state change requested in one update takes effect in the next, which first runs the new
// state's entry (some entries draw) and then its update.

#include <cstdint>
#include <span>

#include "race_items.hpp"
#include "rank_manager.hpp"

namespace native::race::cpu {

// The item holder (ItemHolder, 0x248 bytes per racer) as the previous update left it.
struct ItemHolderView {
    Item held{Item::none};  // +0x8c
    bool spinning{};        // +0x58, a roulette is running
    // An attached object the racer can still release (+0xC8 set and +0x208 clear) with its kind
    // as a single item (tripleRed reads as redShell), and how many are attached (+0x104), from
    // RaceItems::equipped.
    Item trailing{Item::none};
    unsigned attached{};
    // The scene's item activity (not finished, not in a cannon, not falling or lowering). The
    // item world refuses a use without it, and the handler counts down only with it.
    bool usable{true};
};

// The race as the handler reads it this update.
struct ItemSituation {
    unsigned place{1};               // this CPU's live place
    unsigned racers{12};             // AIManager+0x14
    std::span<const unsigned> humans;  // live places of the local humans, in player order
    unsigned cpuMode{};
    // Requests the handler clears each update. Offline nothing sets the defensive use (+0x1a2):
    // every store to it in StaticR clears it.
    bool threat{};
    // 0x807346C4 lets a green shell or banana be held only in the rank manager's front group (the
    // kart's rank entry has the group of type 1, 0x80740D08), not by the live place.
    bool frontGroup{};
    // 0x80744C1C: the blocked-route correction (the controller at AI +0x144 +0x40) is in its
    // state +0x64, not the driving state +0x38 a respawn restores (0x80744C24). Every countdown
    // and use decision waits for it to end.
    bool correcting{};
    // The path descriptor (PH+0xC) holds the point left on the last normal point switch.
    // Its ENPT setting3 bit 7 (0x8073EC84) stops the mushroom countdown. useHere is PH+4 (a
    // switch this update) with the descriptor's setting1 2, the path half of the early use request
    // 0x8073EBF8; the other half is the handler's own shortcut flag.
    bool pauseCountdown{}, useHere{};
    // PH+0x18, set with the path handler from the CPU mode (0x807306AC): the shortcut mode a
    // mushroom entry reads (0x8073BA78). 0 never, 1 below(100) < 50, 2 always.
    unsigned shortcutMode{};
};

struct ItemCommand {
    bool press{};  // controller mask 0x4
    // Raw stick Y for a directional use: 1 forward (12), -1 backward (0), 0 neutral (7). It is
    // held for the three updates of the directional state and pressed only on the first.
    int aim{};
    // The item world's control: the button, and the raw stick Y as (y - 7) / 7.
    race::ItemControl control() const { return {press, aim > 0 ? 5.f / 7 : aim < 0 ? -1.f : 0.f}; }
};

class ItemControl {
public:
    ItemCommand update(const ItemHolderView&, const ItemSituation&, Random&);
    // PH+0x1c, which this handler owns: set on a mushroom entry and cleared on its exit. The
    // route takes it to the next branch choice (0x8073C110 into 0x8073D3B4), which then prefers
    // the points whose ENPT setting1 is 1.
    bool shortcut() const { return shortcutFlag; }
    // 0x80733B60 from a respawn (0x807263B0, 0x8073269C): request idle for the next update
    // unless the handler is in its stopped state (+0x16c), which offline races do not reach here.
    // The state keeps its counters, so only the change runs exits and entries.
    void respawn() { pending = State::idle; }

private:
    enum class State : std::uint8_t { none, idle, attached, use, mushroom, forward, backward, hold };

    State state{State::none}, pending{State::idle};
    unsigned counter{};  // +0x19c, press pacing
    int delay{};         // +0x1a8, eligible updates before a use
    bool act{};          // +0x1a0, this update decided to use
    int direction{};     // +0x1a4: 0 now, 1 forward, 2 backward
    bool shortcutFlag{};

    void enter(const ItemHolderView&, const ItemSituation&, Random&);
    void idle(const ItemHolderView&, const ItemSituation&, ItemCommand&, Random&);
    void directional(const ItemHolderView&, ItemCommand&, int aim);
    // 0x807348C0: place 1 throws backward, last place forward, others draw below 100 and, in
    // CPU modes 1 and 2, may aim at a human one place away (0x807347B8).
    int decide(const ItemHolderView&, const ItemSituation&, bool attached, Random&) const;
    void finish(ItemCommand&, State afterPress);
};

}  // namespace native::race::cpu
