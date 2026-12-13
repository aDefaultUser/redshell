#include <array>
#include <bit>
#include <cstdio>
#include <cstdlib>

#include "course.hpp"

using namespace port::course;

static void require(bool condition) {
    if (!condition) {
        std::fputs("Course or random sequence check failed\n", stderr);
        std::abort();
    }
}

static void checkDraws() {
    Random generator(0x12345678u);
    const Draw first = generator.next();
    require(first.state == 0xAD636F0EF0587BB5ull);
    require(first.integer() == 0xAD636F0Eu);
    require(first.below(17) == 11);
    require(first.below(0) == 0);
    require(first.below(1) == 0);
    require(first.below(0xFFFFFFFFu) == first.integer() - 1);
    require(first.fraction() == static_cast<float>(0xAD636F0Eu) * 0x1p-32f);
    require(first.scaled(-7.5) == static_cast<float>(-7.5 * first.fraction()));
    require(std::bit_cast<uint32_t>(first.scaled(-0.0)) == 0x80000000u);
    require(generator.next().state == 0x057AD638D3312062ull);
    require(generator.next().state == 0xE0C252FCF66EE97Full);
    generator.reset();
    require(generator.next().state == first.state);
    Random zero(0);
    require(zero.next().integer() == 0);
    require(zero.next().integer() == 0x7CE9DF5Au);
    require(Draw{0xFFFFFFFF00000000ull}.fraction() == 1.0f);
    require(Draw{0xFFFFFF7F00000000ull}.fraction() < 1.0f);
    for (unsigned i = 0; i < 1024; ++i) {
        const Draw sample = generator.next();
        require(sample.below(stockCount) < stockCount);
        require(sample.fraction() >= 0.0f && sample.fraction() <= 1.0f);
    }
}

static void checkStock() {
    std::array<uint32_t, stockCount> courses{};
    for (uint32_t i = 0; i < courses.size(); ++i) courses[i] = (i * 7 + 19) % stockCount;
    auto read = [&](uint32_t slot) {
        require(slot < courses.size());
        return courses[slot];
    };
    for (uint32_t i = 0; i < courses.size(); ++i) {
        require(courseAt(i, read) == courses[i]);
        require(findSlot(courses[i], read) == i);
        require(courseIndex(i, read) == courses[i]);
        require(trackFromList(i, true) == i);
        require(trackFromList(i, false) == customBase + i);
    }
    const auto replaced = courses[3];
    courses[3] = courses[1];
    require(findSlot(courses[1], read) == 1);
    require(!findSlot(replaced, read));
    require(courseAt(stockCount, read) == 8);
    require(courseAt(0xFFFFFFFFu, read) == 8);
    require(courseIndex(32, read) == 32);
    require(courseIndex(noTrack, read) == noTrack);
    require(courseIndex(customBase + 7, read) == 7);
}

static void checkVariants() {
    constexpr std::array<uint32_t, 8> cupOrder{0, 4, 1, 5, 2, 6, 3, 7};
    for (uint32_t cup = 0; cup < cupOrder.size(); ++cup) require(displayIndex(cup) == cupOrder[cup]);
    require(displayIndex(64) == 0);
    require(displayIndex(73) == 9);
    require(!isCustom(255) && isCustom(256) && !isCustom(noTrack) && !isCustom(0xFFFFFFFFu));
    require(trackFromList(32, true) == customBase);
    require(trackFromList(32, false) == customBase + 32);
    for (uint32_t index = 0; index < 128; ++index) {
        const auto position = cupSlot(index, true);
        require(position.cup == customCupBase + index / 4);
        require(position.slot == index % 4);
        const auto raw = cupSlot(trackFromList(index, false), false);
        require(raw.cup == position.cup && raw.slot == position.slot);
    }
    auto extras = [](uint32_t index) {
        require(index == 7);
        return uint16_t{2};
    };
    require(variantCount(4, extras) == 1);
    require(variantCount(noTrack, extras) == 1);
    const auto count = static_cast<uint8_t>(variantCount(customBase + 7, extras));
    require(count == 3);
    require(selectVariant(2, count) == 2);
    require(selectVariant(3, count) == 0);
    require(selectVariant(1, 0) == 0);
}

int main() {
    checkDraws();
    checkStock();
    checkVariants();
    std::puts("Course lookup, variant and random sequence checks passed");
}
