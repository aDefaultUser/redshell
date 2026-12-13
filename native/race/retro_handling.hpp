#pragma once

#include <cmath>

// The mini-turbo stages and Retro Rewind's handling rules that course::Driver applies, apart
// from the driver so their gates can be checked on their own.
namespace native::course {

// The boost panel and mushroom floor (808B5CB0, 115). Retro Rewind's 803D0934 scales it by the
// class multiplier only outside Time Trials and when that multiplier exceeds 1.
constexpr float rawPanelFloor(float scale, bool timeTrial) { return !timeTrial && scale > 1 ? 115 * scale : 115; }

// 0x8057B9BC: a raw floor at the shrink, engine and surface factors. A boost ramp or half-pipe
// ground or flight (status +4 bit 31, +8 0x1600) drops the shrink.
constexpr float effectiveFloor(float raw, float shrink, float performance, float surface, bool ignoreShrink) {
    return raw * ((ignoreShrink ? 1.f : shrink) * (performance * surface));
}

// Who charges and how: the chassis (karts and bikes keep their own update whatever the drift
// type), Retro Rewind's rules, its pack's ultra mini-turbos and the drift type in effect.
struct TurboRules {
    bool retro{}, bike{}, ultra{};
    unsigned driftType{};
};

// KartMove+0xFC from the first (+0xFE) and second (+0x100) charges: 1 charging, 2 mini-turbo,
// 3 super and 4 ultra. PAL karts reach super above 300. Retro Rewind karts (803D2DA4) reach it
// from 300 and, with ultra mini-turbos, ultra from 550. Its outside drift bikes (803D2E00) reach
// super from 570 of their only charge, and only with ultra mini-turbos.
constexpr unsigned turboStage(const TurboRules& rules, unsigned first, unsigned second) {
    if (first <= 270) return 1;
    if (!rules.retro) return !rules.bike && second > 300 ? 3 : 2;
    if (rules.bike) return rules.ultra && rules.driftType == 1 && first >= 570 ? 3 : 2;
    return rules.ultra && second >= 550 ? 4 : second >= 300 ? 3 : 2;
}

// One charging update (0x8057EE50 karts, 0x80588888 bikes). The first charge stops above 270,
// where a kart's second charge starts on the same update. PAL stops at stage 2 for bikes and 3 for
// karts. Retro Rewind charges a bike's first count on until stage 3, and a kart's second until
// ultra.
constexpr void chargeTurbo(const TurboRules& rules, unsigned& first, unsigned& second, unsigned gain) {
    const unsigned stage = turboStage(rules, first, second);
    if (rules.bike) {
        if (stage == 1 || (rules.retro && stage == 2)) first += gain;
        return;
    }
    if (stage > (rules.retro ? 3u : 2u)) return;
    if (stage == 1) first += gain;
    if (first > 270) second += gain;
}

// A release from stage 2 or above (0x80582F9C, Retro Rewind's 803D2EAC): the vehicle's duration,
// three times as long from stage 3. A release at ultra sets the racer's mark (80439BFC), and every
// release while it lasts starts from one and a half times the duration, rounded down.
constexpr unsigned releaseDuration(unsigned stage, unsigned miniTurbo, bool& ultraMark) {
    if (stage == 4) ultraMark = true;
    const unsigned duration = ultraMark ? miniTurbo * 3 >> 1 : miniTurbo;
    return stage > 2 ? duration * 3 : duration;
}

// KartBoost slot 0's speed factor. While the mark lasts, Retro Rewind's 803D2F58 raises it, less
// for inside drift. The mark ends on an update without any boost.
constexpr float miniTurboFactor(bool ultraMark, unsigned driftType) {
    return !ultraMark ? 1.2f : driftType == 2 ? 1.236f : 1.32f;
}

// Retro Rewind's brake drift (803C8F00): always in 200cc and 500cc, otherwise by its Brake Drift
// setting outside Time Trials.
constexpr bool brakeDriftAllowed(bool heavy, bool setting, bool timeTrial) { return heavy || (setting && !timeTrial); }

// 803C91B0: the dedicated input (bit 0x10) with accelerate, brake and drift held under manual
// controls (status +4 low bits 0xF), on the ground (+4 bit 18), without a boost or boost ramp
// (+4 bits 20 and 31). 803C922C then sets the acceleration to -1.5 before the speed update.
struct BrakeDriftState {
    bool dedicated{}, accelerate{}, brake{}, drift{}, manual{}, grounded{}, boosting{}, ramp{};
};
constexpr bool brakeDrifting(const BrakeDriftState& s) {
    return s.dedicated && s.accelerate && s.brake && s.drift && s.manual && s.grounded && !s.boosting && !s.ramp;
}

// Retro Rewind's fast fall in 200cc and 500cc (803C93E0 for the dynamics, 803C9484 for the
// wheels). From the second airborne update, or the 20th after a drift press on the last grounded
// update (status +0x96), the raw vertical stick held up, x twice its tilt, makes the dynamics'
// gravity -1.3 - .39x and the wheels' -1.3 * (1 + .3x), both fused as the original computes them.
// A half-pipe flight keeps the dynamics at -1.3.
struct FallGravity {
    float dynamics{-1.3f}, wheels{-1.3f};
};
inline FallGravity fastFallGravity(unsigned airFrames, bool delayed, float vertical, bool halfPipeFlight) {
    const bool falling = airFrames > 1 && (!delayed || airFrames > 19);
    const float tilt = falling && vertical > 0 ? vertical + vertical : 0.f;
    return {halfPipeFlight ? -1.3f : std::fma(-.39f, tilt, -1.3f), -1.3f * std::fma(.3f, tilt, 1.f)};
}

}  // namespace native::course
