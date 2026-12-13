#include "field.hpp"

#include <cstdio>
#include <cstdlib>
#include <limits>

namespace {
using namespace port::field;

void check(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "field test failed: %s\n", message);
        std::exit(1);
    }
}

void inventory() {
    Inventory stack;
    stack.slots = {11, 22, 33};
    stack.timer = 120;
    stack.counters = {45, 64};
    stack.assign(6, 3, 7, 0xf4);
    check(stack.item == 6 && stack.quantity == 3 && stack.flags == 7 && stack.property == 0xf4, "assign stack");
    check(stack.timer == 0 && stack.counters == std::array<uint32_t, 2>{}, "fresh timers");
    check(!stack.consume(1) && stack.quantity == 2 && stack.slots[1] == 22, "partial consumption");
    check(stack.consume(2), "last use");
    check(stack.item == Inventory::noItem && stack.quantity == 0 && stack.flags == 0 && stack.property == 0,
          "empty item");
    check(stack.slots == std::array<uint32_t, 3>{}, "release held slots");
    check(!stack.consume(1) && stack.quantity == 0xffffffffu, "unsigned quantity underflow");
    stack.clear();
    check(stack.quantity == 0 && stack.item == Inventory::noItem, "explicit clear");
}

void contacts() {
    ContactList log;
    check(!log.closest({~0u}, -1), "empty search");
    log.push({1, 8, 3.0f});
    log.push({2, 31, 7.0f});
    log.push({2, 1, 7.0f});
    log.push({4, 0xffe1, 9.0f});
    log.push({1, 8, std::numeric_limits<float>::quiet_NaN()});
    check(log.closest({2}, 0) == &log.entries[1], "first equal depth wins");
    check(log.closest({6, 1u << 31}, 0) == &log.entries[1], "attribute bit 31");
    check(log.closest({6, 1u << 1}, 0) == &log.entries[3], "ignore high attribute bits");
    check(log.closest({1}, 0) == &log.entries[0], "NaN depth ignored");
    check(!log.closest({~0u}, 9) && !log.selected, "strict floor");
    check(!log.closest({~0u, 0}, 0), "empty attribute mask");
    check(!log.closest({~0u}, std::numeric_limits<float>::quiet_NaN()), "NaN floor");
    log.reset();
    check(log.types == 0 && log.count == 0 && !log.selected, "reset all contact metadata");
    for (uint32_t i = 0; i < 64; ++i) log.push({i == 63 ? 2u : 1u, 1, static_cast<float>(i)});
    log.push({4, 0xffff, 99});
    check(log.count == 64 && log.types == 7, "full buffer retains combined mask");
    check(log.entries[62].depth == 62 && log.entries[63].depth == 99, "last slot replacement");
    check(log.entries[63].replaceField(5, 8, 0x0700) == 0xf8ff && log.entries[63].attribute == 0xfdff,
          "masked attribute write");
    log.entries[63].replaceField(1, 32, 0xffff);
    check(log.entries[63].attribute == 0, "oversize shift");
    log.entries[63].replaceField(5, 64, 0);
    check(log.entries[63].attribute == 5, "wrapped shift");
}

void ground() {
    const GroundGrid grid{3, 3, 6};
    const GroundCell cell{13, 18, 35};
    const auto root = grid.lookup(cell, [](uint32_t offset) {
        check(offset == 4 * (1 + 2 * 8 + 4 * 64), "packed root offset");
        return 0x80000140u;
    });
    check(root.offset() == 320 && root.shift == 3, "root leaf");
    unsigned depth = 0;
    const auto block = grid.lookup(cell, [&](uint32_t offset) {
        switch (depth++) {
            case 0:
                return 0x800u;
            case 1:
                check(offset == 0x800 + 1 * 4, "x child");
                return 32u;
            case 2:
                check(offset == 0x820 + 6 * 4, "yz child");
                return 32u;
            default:
                check(offset == 0x840 + 5 * 4, "xz child");
                return 0x80000044u;
        }
    });
    check(block.offset() == 0x884 && block.nodeOffset == 0x840 && block.shift == 0 && depth == 4, "nested leaf");
}
}  // namespace

int main() {
    inventory();
    contacts();
    ground();
    std::puts("field inventory, contact and ground checks passed");
}
