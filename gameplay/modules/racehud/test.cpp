#include <cstdio>
#include <cstdlib>
#include <limits>

#include "racehud.hpp"

using namespace port::racehud;
void check(bool ok) {
    if (!ok) std::abort();
}
int main() {
    std::array<Animation, 4> animations{
        {{true, true, 1, 0}, {true, false, -1, 0}, {true, true, 0, 0}, {false, true, 1, 0}}};
    LocalControl ctrl{animations, true, true, true, false, {Phase::hidden, 0}};
    process(ctrl);
    check(!animations[0].active && animations[0].savedSpeed == 1);
    check(!animations[1].active && animations[1].savedSpeed == -1);
    check(animations[2].active && animations[2].savedSpeed == 0);
    check(!animations[3].active && animations[3].savedSpeed == 0);
    check(ctrl.fade.phase == Phase::appearing && ctrl.fade.progress == .05f);
    ctrl.paused = false;
    ctrl.visible = false;
    animations[0].speed = 3;
    process(ctrl);
    check(animations[0].active && animations[0].speed == 1 && animations[0].savedSpeed == 0);
    check(!animations[1].active && animations[1].speed == -1 && animations[1].savedSpeed == 0);
    check(ctrl.fade.progress == .05f);
    ctrl.visible = true;
    for (int i = 1; i < 20; ++i) process(ctrl);
    check(ctrl.fade.phase == Phase::shown && ctrl.fade.progress == -1);
    ctrl.requestShow = false;
    ctrl.requestHide = true;
    for (int i = 0; i < 20; ++i) process(ctrl);
    check(ctrl.fade.phase == Phase::hidden && ctrl.fade.progress == 0);
    auto special = advance({Phase::appearing, std::numeric_limits<float>::quiet_NaN()});
    check(std::isnan(special.result.progress) && !special.complete);
    for (int section = 0; section < 256; ++section) {
        const bool page = (section >= 106 && section <= 107) || (section >= 110 && section <= 111);
        unsigned calls = 0;
        const auto id = playerId(
            section,
            [&]() -> std::optional<uint32_t> {
                ++calls;
                return 512;
            },
            [&] {
                ++calls;
                return 0xfffffffeu;
            });
        check(id == (page ? 512u : 254u) && calls == 1);
    }
    check(playerId(110, [] { return std::optional<uint32_t>{}; }, [] { return 2u; }) == UINT32_MAX);
    check(retroPlayer(5, false, [] {
              std::abort();
              return 1;
          }) == 5);
    check(retroPlayer(5, true, [] { return 258; }) == 2);
    check(countDownMode(3) && countDownMode(10) && !countDownMode(8));
    check(versusMode(7) && versusMode(8) && !versusMode(9));
    Time cached{};
    std::array<unsigned, 7> digits{};
    unsigned calls = 0;
    auto store = [&](Time t, Time) { cached = t; };
    auto emit = [&](unsigned index, unsigned digit) {
        check(index == calls++);
        digits[index] = digit;
    };
    refresh({99, 30, 22, 0}, store, emit);
    check(calls == 0 && cached.valid == 0);
    refresh({500, 15, 47, 1}, store, emit);
    check(cached == Time{500, 15, 47, 1});
    check(digits == std::array<unsigned, 7>{9, 9, 5, 9, 9, 9, 9});
    check(Time{3, 115, 2100, 1}.digits() == std::array<unsigned, 7>{0, 3, 9, 9, 9, 9, 9});
    check(Time{14, 5, 27, 1}.digits() == std::array<unsigned, 7>{1, 4, 0, 5, 0, 2, 7});
    std::puts("racehud: passed");
}
