#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <limits>

#include "collision.hpp"

using namespace port::collision;

static unsigned checks;

static void expect(bool value, const char* description) {
    ++checks;
    if (value) return;
    std::fprintf(stderr, "collision check %u failed: %s\n", checks, description);
    std::exit(1);
}

static void testIterators() {
    const std::array<std::uint32_t, 7> flags{2, 0, 5, 8, 17, 2, 0};
    const auto read = [&](auto index) { return flags.at(index); };
    for (auto group : groups) {
        const auto mask = static_cast<std::uint32_t>(group);
        auto cursor = seek(0, flags.size(), group, read).cursor();
        for (unsigned i = 0; i < flags.size(); ++i) {
            if (!(flags[i] & mask)) continue;
            expect(cursor == i, "group members keep list order");
            cursor = seek(cursor + 1, flags.size(), group, read).cursor();
        }
        expect(cursor == capacity, "finished iterator");
    }
    expect(seek(0, -1, Group::object, read).cursor() == capacity, "negative count");
    expect(seek(0, 0, Group::item, read).cursor() == capacity, "empty list");
}

static void testShapes() {
    const auto unit = Sphere::create(1.25, 0.25, 2);
    expect(unit.padded == 1.5f && unit.flags == 0x402, "creation");
    const auto resized = Sphere::resize(1, 0.5, unit.flags);
    const auto bounds = resized.xBounds(-0.5);
    expect(bounds.min == -2 && bounds.max == 1 && resized.flags == 0xC02, "resize");
    const auto tiny = Sphere::create(1, 0x1p-24, 0);
    expect(tiny.padded == 1, "padding rounds before bounds");
    const Cache cache{2, -1, 4, 5};
    expect(cache.contains(5, -4, 1, 4), "touching both edges of cached box");
    expect(!cache.contains(5, -4.01f, 1, 4), "outside Z");
    expect(!cache.contains(5.01f, -4, 1, 4), "outside X");
    expect(!cache.contains(2, -1, 4, 2), "new mask");
    expect(!cache.contains(2, -1, 4, 4, 4), "invalid cache");
    expect(!cache.contains(2, -1, 5, 1), "larger sphere");
    expect(!cache.contains(std::numeric_limits<float>::quiet_NaN(), -1, 0, 1), "unordered cache coordinate");
}

static void testSweep() {
    std::array<End, capacity> ends{};
    std::array<Start, capacity> starts{};
    std::array<Unit, capacity> units{};
    std::array<std::uint8_t, capacity> result{};
    const auto broad = Query::around(0, 0, 500, 1);
    expect(collect(broad, {}, {}, {}, result) == 0, "empty sweep");
    for (unsigned i = 0; i < capacity; ++i) {
        auto index = static_cast<std::uint8_t>(i);
        starts[i] = {float(i) - 2, index, index};
        ends[i] = {float(i) + 2, index};
        units[i] = {{-1, 1}, 1};
    }
    expect(collect(broad, ends, starts, units, result) == capacity, "entire sweep fits");
    expect(result[0] == 255 && result[255] == 0, "descending order");
    auto count = collect(Query::around(1, 100, 0, 1), ends, starts, units, result);
    expect(count == 5 && result[0] == 102 && result[4] == 98, "touching X and Z");
    // Only strict separation eliminates a candidate, even for unordered bounds.
    units[100].x.min = std::numeric_limits<float>::quiet_NaN();
    units[100].x.max = units[100].x.min;
    units[98].flags |= disabled;
    units[99].flags = 2;
    count = collect(Query::around(-1, 100, 0, 1), ends, starts, units, result);
    expect(count == 3 && result[2] == 100, "disabled, different type and unordered X");
    for (unsigned i = 0; i < capacity; ++i) {
        units[i] = {Interval::around(i % 7, 2), (i % 5 == 0 ? disabled : 0u) | (1u << (i % 4))};
    }
    for (int z = 0; z < 256; ++z) {
        for (unsigned radius : {0, 1, 2, 4, 10}) {
            const auto query = Query::around(z % 9, z, radius, 5);
            const auto found = collect(query, ends, starts, units, result);
            unsigned expected = 0;
            for (int i = 255; i >= 0; --i) {
                const auto& unit = units[i];
                if (starts[i].z > query.z.max || ends[i].z < query.z.min) continue;
                if (unit.x.min > query.x.max || unit.x.max < query.x.min) continue;
                if ((unit.flags & disabled) || !(unit.flags & query.types)) continue;
                expect(expected < found && result[expected] == i, "sweep agrees with exhaustive scan");
                ++expected;
            }
            expect(expected == found, "exhaustive candidate count");
        }
    }
}

int main() {
    testIterators();
    testShapes();
    testSweep();
    std::printf("collision: %u standalone checks passed\n", checks);
}
