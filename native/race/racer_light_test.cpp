// Checks of the light set and light map header validation on synthetic files: the declared
// length may be the file size, zero (the records decide) or exclude zero padding, and the map
// records counted are the ones the header declares.
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>

#include "racer_light.hpp"

namespace {
using native::Archive;
using native::Bytes;
using native::race::RacerLighting;

int failures = 0;
void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        std::cerr << "FAIL " << what << "\n";
    }
}

void put16(Bytes& b, std::size_t at, unsigned v) { b[at] = std::uint8_t(v >> 8), b[at + 1] = std::uint8_t(v); }
void put32(Bytes& b, std::size_t at, std::uint32_t v) { put16(b, at, v >> 16), put16(b, at + 2, v & 0xffff); }
void putFloat(Bytes& b, std::size_t at, float f) {
    std::uint32_t v;
    std::memcpy(&v, &f, 4);
    put32(b, at, v);
}

// One world direction light with flags 0x21 and one ambient color.
Bytes lightSet(bool zeroLength = false) {
    Bytes b(0x28 + 0x50 + 8);
    put32(b, 0, 0x4c474854), put32(b, 4, zeroLength ? 0 : std::uint32_t(b.size()));
    b[8] = 2;
    put16(b, 16, 1), put16(b, 18, 1);
    const std::size_t s = 0x28;
    put32(b, s, 0x4c4f424a), put32(b, s + 4, 0x50);
    put16(b, s + 0x16, 0x21);
    putFloat(b, s + 0x1c, 1);  // origin (0, 1, 0), target at the origin
    putFloat(b, s + 0x30, 1);
    b[s + 0x34] = b[s + 0x35] = b[s + 0x36] = 200, b[s + 0x37] = 255;
    b[0x28 + 0x50 + 3] = 255;
    return b;
}

// maps records, each lighting with source 0, and a declared length.
Bytes lightMaps(unsigned maps, std::uint32_t length) {
    Bytes b(0x20 + 0x13c * std::size_t{maps});
    put32(b, 0, 0x4c4d4150), put32(b, 4, length);
    put16(b, 16, maps);
    for (unsigned m = 0; m < maps; ++m) {
        const std::size_t r = 0x20 + 0x13c * m;
        put32(b, r, 0x4c544558);
        put16(b, r + 0x10, 32);
        put16(b, r + 0x3a, 1);
        putFloat(b, r + 0x3c, 1);
    }
    return b;
}
Bytes exactMaps(unsigned maps) {
    auto b = lightMaps(maps, 0);
    put32(b, 4, std::uint32_t(b.size()));
    return b;
}

const Archive common{{"lightset/default.blight", lightSet()}, {"lightset/default.blmap", exactMaps(2)}};

bool skipped(const RacerLighting& lighting, const std::string& what) {
    for (const auto& note : lighting.diagnostics())
        if (note.starts_with("course " + what + " skipped")) return true;
    return false;
}

void accepts(const std::string& name, Bytes lights, Bytes maps, bool lightsOk, bool mapsOk) {
    const RacerLighting lighting(
        Archive{{"posteffect/posteffect.blight", std::move(lights)}, {"posteffect/posteffect.blmap", std::move(maps)}},
        common);
    check(skipped(lighting, "light set") != lightsOk, name + ": light set");
    check(skipped(lighting, "light maps") != mapsOk, name + ": light maps");
}
}  // namespace

int main() {
    const auto edit = [](Bytes b, auto change) {
        change(b);
        return b;
    };
    accepts("exact files", lightSet(), exactMaps(2), true, true);
    accepts("zero length set", lightSet(true), exactMaps(2), true, true);
    accepts("zero length set, zero padding", edit(lightSet(true), [](Bytes& b) { b.resize(b.size() + 8); }),
            exactMaps(2), true, true);
    accepts("zero length set, data past it", edit(lightSet(true), [](Bytes& b) { b.push_back(1); }), exactMaps(2),
            false, true);
    accepts("three maps", lightSet(), exactMaps(3), true, true);
    // The records end at the third map, so its data is not trailing padding.
    accepts("three maps, zero length", lightSet(), lightMaps(3, 0), true, true);
    accepts("two maps, zero length", lightSet(), lightMaps(2, 0), true, true);
    accepts("zero length maps, zero padding", lightSet(),
            edit(lightMaps(3, 0), [](Bytes& b) { b.resize(b.size() + 16); }), true, true);
    accepts("zero length maps, data past them", lightSet(),
            edit(lightMaps(3, 0), [](Bytes& b) { b.push_back(1); }), true, false);
    accepts("length inside the third map", lightSet(),
            edit(exactMaps(3), [](Bytes& b) { put32(b, 4, 0x20 + 2 * 0x13c); }), true, false);
    accepts("length past the file", lightSet(), edit(exactMaps(2), [](Bytes& b) { put32(b, 4, b.size() + 4); }),
            true, false);
    accepts("one map", lightSet(), exactMaps(1), true, false);
    accepts("three maps declared, two present", lightSet(), edit(exactMaps(2), [](Bytes& b) { put16(b, 16, 3); }),
            true, false);
    accepts("short map header", lightSet(), Bytes(8), true, false);
    if (failures) {
        std::cerr << failures << " lighting check(s) failed\n";
        return 1;
    }
    std::cout << "lighting checks passed\n";
}
