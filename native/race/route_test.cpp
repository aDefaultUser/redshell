// Checkpoint music checks on a small built course.kmp: the CKPT flag bytes that Retro Rewind
// marks with extra word 0x5252, and the gates the lap tracker reports as entered forward.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

#include "laps.hpp"
#include "route.hpp"

using namespace native::race;

namespace {

int failures = 0;
void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        std::printf("FAIL %s\n", what.c_str());
    }
}

struct Writer {
    std::vector<std::uint8_t> bytes;
    void tag(const char* text) { bytes.insert(bytes.end(), text, text + 4); }
    void byte(unsigned v) { bytes.push_back(std::uint8_t(v)); }
    void half(unsigned v) {
        byte(v >> 8);
        byte(v);
    }
    void word(std::uint32_t v) {
        half(v >> 16);
        half(v & 0xffff);
    }
    void number(float f) {
        std::uint32_t v;
        std::memcpy(&v, &f, 4);
        word(v);
    }
};

// Four gates across a straight road along +x at x = 0, 10, 20 and 30, in one looping group.
// Gate 0 is the finish line, and keys sets each gate's key. flags is appended after the gates as is.
std::vector<std::uint8_t> course(unsigned mark, const std::vector<std::uint8_t>& flags,
                                 const std::vector<std::uint8_t>& keys = {0, 255, 255, 255}) {
    constexpr unsigned gates = 4;
    Writer ckpt, ckph;
    ckpt.tag("CKPT");
    ckpt.half(gates);
    ckpt.half(mark);
    for (unsigned i = 0; i < gates; ++i) {
        const float x = 10.f * float(i);
        for (float v : {x, -10.f, x, 10.f}) ckpt.number(v);
        ckpt.byte(0);
        ckpt.byte(keys[i]);
        ckpt.byte(i == 0 ? 255 : i - 1);
        ckpt.byte(i + 1 == gates ? 255 : i + 1);
    }
    ckpt.bytes.insert(ckpt.bytes.end(), flags.begin(), flags.end());
    ckph.tag("CKPH");
    ckph.half(1);
    ckph.half(0);
    ckph.byte(0);
    ckph.byte(gates);
    for (unsigned link : {0u, 255u, 255u, 255u, 255u, 255u}) ckph.byte(link);
    for (unsigned link : {0u, 255u, 255u, 255u, 255u, 255u}) ckph.byte(link);
    ckph.half(0);

    constexpr unsigned base = 12 + 4 + 2 * 4;
    Writer file;
    file.tag("RKMD");
    file.word(std::uint32_t(base + ckpt.bytes.size() + ckph.bytes.size()));
    file.half(2);
    file.half(base);
    file.word(2520);
    file.word(0);
    file.word(std::uint32_t(ckpt.bytes.size()));
    file.bytes.insert(file.bytes.end(), ckpt.bytes.begin(), ckpt.bytes.end());
    file.bytes.insert(file.bytes.end(), ckph.bytes.begin(), ckph.bytes.end());
    return file.bytes;
}

void flags() {
    const auto marked = readRoute(course(0x5252, {0, 1, 2, 5}));
    check(marked.checkpoints.size() == 4, "gates read");
    check(marked.checkpointMusic == std::vector<std::uint8_t>{0, 1, 2, 5}, "marked flags read");
    check(readRoute(course(0, {0, 1, 2, 5})).checkpointMusic.empty(), "unmarked flags ignored");
    check(readRoute(course(0x5252, {0, 1})).checkpointMusic.empty(), "short flags ignored");
}

void entered() {
    const auto route = readRoute(course(0x5252, {0, 1, 2, 0}));
    LapTracker laps(route, true);
    laps.reset({5, 0, 0});
    check(laps.entered() == -1, "nothing entered at the start");
    laps.update({15, 0, 0});
    check(laps.entered() == 1, "gate 1 entered forward");
    laps.update({16, 0, 0});
    check(laps.entered() == -1, "entered lasts one update");
    laps.update({5, 0, 0});
    check(laps.entered() == -1, "reversing is not entering");
    laps.update({15, 0, 0});
    check(laps.entered() == 1, "gate 1 entered again");
    laps.update({25, 0, 0});
    check(laps.entered() == 2, "gate 2 entered forward");
    laps.hold();
    check(laps.entered() == -1, "a held update enters nothing");
    laps.relocate({15, 0, 0});
    check(laps.entered() == -1, "a relocation enters nothing");
}

// Retro Rewind's fall area check (803CBB60).
void fallAreas() {
    auto area = [](unsigned route, unsigned first, unsigned end) {
        CourseArea a{};
        a.type = 10;
        a.route = std::uint8_t(route);
        a.setting1 = std::uint16_t(first);
        a.setting2 = std::uint16_t(end);
        return a;
    };
    auto checkpoints = [](const CourseArea& a, std::uint16_t count) {
        std::string taken;
        for (std::uint16_t c = 0; c < count; ++c) taken += fallAreaApplies(a, c, 0) ? '1' : '0';
        return taken;
    };
    check(fallAreaApplies(area(1, 0, 3), 0, 3) && !fallAreaApplies(area(1, 0, 3), 0, 2), "route 1 equal key");
    check(fallAreaApplies(area(1, 1, 3), 0, 2) && !fallAreaApplies(area(1, 1, 3), 0, 3), "route 1 other key");
    check(!fallAreaApplies(area(1, 2, 3), 0, 3) && !fallAreaApplies(area(1, 2, 3), 0, 2), "route 1 other setting");
    check(!fallAreaApplies(area(1, 0, 256), 0, 0), "a key byte never matches past 255");
    check(checkpoints(area(255, 2, 5), 7) == "0011100", "a range ends before setting 2");
    check(checkpoints(area(255, 5, 2), 7) == "1100011", "a range wraps past the last checkpoint");
    check(checkpoints(area(255, 3, 3), 7) == "0000000", "equal nonzero settings take nothing");
    check(checkpoints(area(255, 0, 3), 5) == "11100", "a range from checkpoint 0");
    check(checkpoints(area(255, 0, 0), 3) == "111" && checkpoints(area(0, 2, 5), 7) == "1111111",
          "zero settings and other routes always apply");
    check(!fallAreaApplies(area(255, 2, 5), 0xffff, 0) && fallAreaApplies(area(255, 5, 2), 0xffff, 0),
          "no checkpoint is past every range");
}

// RaceManager::Player +0x27 is the last key checkpoint crossed, which a regular gate keeps. It is
// neither the lap nor the highest key (the course's last key, 2, from the start), so a route 1 fall
// area follows it.
void currentKey() {
    const auto route = readRoute(course(0, {}, {0, 1, 255, 2}));
    LapTracker laps(route, true);
    laps.reset({5, 0, 0});
    check(laps.currentKey() == 0, "the start line's key");
    laps.update({15, 0, 0});
    check(laps.currentKey() == 1 && laps.currentLap() == 0, "gate 1 sets key 1 in lap 0");
    laps.update({25, 0, 0});
    check(laps.currentKey() == 1 && laps.checkpoint() == 2, "a regular gate keeps the key");
    CourseArea area{};
    area.route = 1;
    area.setting2 = 1;
    check(fallAreaApplies(area, 2, laps.currentKey()) && !fallAreaApplies(area, 2, std::uint8_t(laps.currentLap())) &&
              !fallAreaApplies(area, 2, 2),
          "a route 1 area follows the key, not the lap or the highest key");
}

}  // namespace

int main() {
    try {
        flags();
        entered();
        fallAreas();
        currentKey();
    } catch (const std::exception& error) {
        std::printf("FAIL %s\n", error.what());
        ++failures;
    }
    std::printf(failures ? "%d failures\n" : "PASS\n", failures);
    return failures ? 1 : 0;
}
