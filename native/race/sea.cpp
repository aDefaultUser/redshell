#include "sea.hpp"

#include <algorithm>
#include <limits>

#include "route.hpp"
#include "table_trig.hpp"

namespace native::course {
namespace {

constexpr float pi = 3.14159265358979f;

// ObjPsea: a wave of 140 about 649 above the placement, a turn every 1200 updates of a counter
// that runs from 0 to 1201 (it restarts after a value above 1200), all raised by 9590.4.
constexpr float pseaRise = 9590.3994140625f, pseaAmplitude = 140;
constexpr std::uint32_t pseaCounterPeriod = 1202;
constexpr float pseaStep = 6.28318548f / 1200;

// venice_nami adds a wave of 80 with a period of 400 race timer updates to its ramp.
constexpr float namiAmplitude = 80;
constexpr std::int32_t namiPeriod = 400;

float setting(const race::CourseObject& object, unsigned index) {
    return float(std::int16_t(object.settings[index]));
}

// fctiwz: toward zero, saturated, and the lowest value for NaN (a zero rate divides by zero).
std::int32_t truncated(float value) {
    if (!(value > -2147483648.f)) return std::numeric_limits<std::int32_t>::min();
    if (value >= 2147483648.f) return std::numeric_limits<std::int32_t>::max();
    return std::int32_t(value);
}

// The ramp's 32-bit update arithmetic, which wraps.
std::int32_t plus(std::int32_t a, std::int32_t b) { return std::int32_t(std::uint32_t(a) + std::uint32_t(b)); }
std::int32_t minus(std::int32_t a, std::int32_t b) { return std::int32_t(std::uint32_t(a) - std::uint32_t(b)); }

}  // namespace

std::optional<SeaLevel> SeaLevel::make(const race::CourseObject& object) {
    SeaLevel sea;
    if (object.id == pseaId) {
        sea.kind = Kind::psea;
        sea.base = object.position.y + 648.f + 1.f;
        return sea;
    }
    if (object.id != namiId) return std::nullopt;
    // 0x8082E854: settings 0 and 6 are the rates in hundredths per update, 2, 4 and 1 the
    // levels above the placement, 3 and 5 the holds in updates.
    sea.kind = Kind::nami;
    sea.base = object.position.y;
    sea.rate = setting(object, 0) / 100;
    sea.holdRate = setting(object, 6) / 100;
    sea.first = setting(object, 2);
    sea.second = setting(object, 4);
    sea.last = setting(object, 1);
    sea.firstHold = std::int16_t(object.settings[3]);
    sea.secondHold = std::int16_t(object.settings[5]);
    sea.toFirst = truncated(sea.first / sea.rate);
    sea.toSecond = truncated((sea.second - (sea.first + setting(object, 3) * sea.holdRate)) / sea.rate);
    sea.toLast = truncated((sea.last - (sea.second + setting(object, 5) * sea.holdRate)) / sea.rate);
    return sea;
}

// 0x8082F148, with its order of single precision steps.
float SeaLevel::ramp(std::int32_t timer) const {
    if (timer < toFirst) return base + float(timer) * rate;
    const std::int32_t firstEnd = plus(toFirst, firstHold);
    if (timer < firstEnd) return (base + first) + holdRate * float(minus(timer, toFirst));
    const std::int32_t secondStart = plus(firstEnd, toSecond);
    if (timer < secondStart)
        return rate * float(minus(timer, firstEnd)) + ((base + first) + float(firstHold) * holdRate);
    const std::int32_t secondEnd = plus(secondStart, secondHold);
    if (timer < secondEnd) return (base + second) + holdRate * float(minus(timer, secondStart));
    if (timer < plus(secondEnd, toLast))
        return rate * float(minus(timer, secondEnd)) + ((base + second) + float(secondHold) * holdRate);
    return base + last;
}

float SeaLevel::level(const ObjectClock& clock) const {
    if (kind == Kind::psea) {
        // 0x8082C634 reads its counter before counting the update.
        const auto counter = (clock.updates ? clock.updates - 1 : 0) % pseaCounterPeriod;
        const float wave = pseaAmplitude * trig::sinIndex(trig::indexPerRadian * (pseaStep * float(counter)));
        return pseaRise + (base + wave);
    }
    // 0x8082EF80 at RaceManager +0x20.
    const std::int32_t timer = clock.raceTimer;
    const auto turn = float(2 * (timer % namiPeriod));
    const float wave = namiAmplitude * trig::sinIndex(trig::indexPerRadian * (pi * turn / float(namiPeriod)));
    return ramp(timer) + wave;
}

SeaContact seaContact(float level, float lowestTire, bool resistant, float waterSpeed) {
    SeaContact contact;
    contact.falls = lowestTire < level - 260;
    const float depth = level - lowestTire;
    contact.wet = depth > 0;
    if (contact.wet && !resistant) contact.speedFactor = 1 - (1 - waterSpeed) * std::min(depth / 100, 1.f);
    return contact;
}

}  // namespace native::course
