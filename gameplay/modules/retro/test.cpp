#include "retro.hpp"

#include <cstdio>
#include <cstdlib>

namespace {

using namespace port::retro;

void check(bool ok, int line) {
    if (ok) return;
    std::fprintf(stderr, "Retro rules failed at line %d\n", line);
    std::exit(1);
}
#define CHECK(...) check((__VA_ARGS__), __LINE__)

void driftAndCollision() {
    DriftState state{DriftState::active, DriftState::manual | 1u};
    CHECK(!state.applyManual(true));
    CHECK(!state.autoDrift(true).wasDrifting);
    CHECK(state.applyManual(false));
    CHECK(state.filtered(0, false) == 0);
    CHECK(state.filtered(1, false) == state.flags);
    CHECK(state.filtered(0, true) == state.flags);
    const auto reset = state.autoDrift(false);
    CHECK(reset.wasDrifting && reset.reset && !reset.drifting);
    CHECK(state.autoDrift(true).drifting && !state.autoDrift(true).reset);
    CHECK(!state.cancelFromInput(false));
    state.input |= 4;
    CHECK(!state.cancelFromInput(true));
    CHECK(state.cancelFromInput(false));
    CHECK(state.flags == (DriftState::manual | 1u) && state.input == 4);
    CHECK(state.filtered(1, false) == 0);
    CHECK(state.filtered(2, false) == state.flags);
    CollisionEffect effect{42};
    effect.clear();
    CHECK(effect.value == 0);
}

void teams() {
    CHECK(teamMode(0x100000, true) == Teams::custom);
    CHECK(teamMode(0x100000, false) == Teams::stock);
    CHECK(teamMode(0, true) == Teams::stock);
    CHECK(teammates(Teams::custom, 2, 2));
    CHECK(!teammates(Teams::stock, 2, 2));
    CHECK(!teammates(Teams::custom, 6, 6));
    CHECK(!teammates(Teams::custom, 4, 5));
    std::array<uint32_t, playerLimit> roster{3, 11, 8, 11};
    auto get = [&](uint32_t i) { return roster[i]; };
    CHECK(rosterIndex(11, get) == 1);
    CHECK(rosterIndex(5, get) == playerLimit);
}

void itemState() {
    HeldItems items;
    CHECK(!items.canUse());
    items.count = 2;
    items.occupied[0] = true;
    CHECK(!items.canUse());
    items.occupied[1] = true;
    CHECK(items.canUse());
    items.count = 4;
    CHECK(!items.canUse());
    items.mode = 0;
    CHECK(items.canUse());

    std::array<int, 4> queue{12, 9, 5, 7};
    auto rotate = [&](uint32_t count) {
        rotateQueue([&] { return count; }, [&](uint32_t i) { return queue.at(i); },
                    [&](uint32_t i, int value) { queue.at(i) = value; });
    };
    rotate(0);
    rotate(1);
    CHECK(queue == std::array{12, 9, 5, 7});
    rotate(3);
    CHECK(queue == std::array{9, 5, 12, 7});
    rotate(4);
    CHECK(queue == std::array{5, 12, 7, 9});

    Inventory inventory;
    inventory.timer = 10;
    inventory.delay = 18;
    inventory.flags.fill(1);
    inventory.counters.fill(2);
    uint8_t flag = 5;
    inventory.assign(7, 3, 9, flag);
    CHECK(!flag && !inventory.option && !inventory.timer && !inventory.delay);
    CHECK(inventory.flags == std::array<uint8_t, 5>{});
    CHECK(inventory.counters == std::array<uint8_t, 4>{});
    inventory.assign(12, 5, 9, flag);
    CHECK(inventory.item == 12 && inventory.quantity == 5 && inventory.option == 9);
}

void roulette() {
    CHECK(nextSlotTimer(0, 0) == UINT32_MAX);
    CHECK(nextSlotTimer(7, 8) == 0);
    CHECK(nextSlotTimer(7, 4) == 6);
    CHECK(itemSlotRow(0, 0) == 0);
    CHECK(itemSlotRow(11, 0) == 10);
    CHECK(itemSlotRow(11, 3) == 2);
    CHECK(!ItemPool{0xff00003fu}.moreThanSix());
    CHECK(ItemPool{0x4003f}.moreThanSix());
    CHECK(ItemPool{~0u}.enabled() == 19);
    CHECK(excludedFromRoulette(15) && !excludedFromRoulette(14));
    CHECK(!excludedFromRoulette(UINT32_MAX));
    unsigned reads = 0;
    auto lookup = [&](uint8_t id) -> std::optional<uint32_t> {
        ++reads;
        if (id == 2) return 7;
        return std::nullopt;
    };
    CHECK(roulettePosition(std::nullopt, 3, lookup) == 3);
    CHECK(roulettePosition(12, 4, lookup) == 4 && reads == 0);
    CHECK(roulettePosition(2, 3, lookup) == 7);
    CHECK(roulettePosition(1, 4, lookup) == 4 && reads == 2);
    CHECK(playerCount(8, 4, 3).value() == 8);
    CHECK(playerCount(0, 4, 3).value() == 4);
    CHECK(playerCount(0, 0, 1).value() == 2);
    CHECK(playerCount(0, 0, 0xabcd0005).value() == 0xabcd0005);
    CHECK(playerCount(13, 0, 0).value() == 12);
}

}  // namespace

int main() {
    driftAndCollision();
    teams();
    itemState();
    roulette();
    std::puts("Retro drift, collision, teams and items passed");
}
