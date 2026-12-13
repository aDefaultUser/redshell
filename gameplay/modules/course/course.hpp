#pragma once

#include <cstdint>
#include <optional>

namespace port::course {
using std::int32_t;
using std::uint16_t;
using std::uint32_t;
using std::uint64_t;
using std::uint8_t;

// One advance supplies every representation of the same random sample.
struct Draw {
    uint64_t state;

    constexpr uint32_t integer() const { return static_cast<uint32_t>(state >> 32); }
    constexpr uint32_t below(uint32_t bound) const {
        return static_cast<uint32_t>((uint64_t{integer()} * bound) >> 32);
    }

    // Round the sample before applying the scale. The largest samples round to 1.
    static constexpr float normalize(float sample, double factor = 0x1p-32) {
        return static_cast<float>(factor * sample);
    }
    static constexpr float scale(float fraction, double limit) { return static_cast<float>(limit * fraction); }
    constexpr float fraction() const { return normalize(static_cast<float>(integer())); }
    constexpr float scaled(double limit) const { return scale(fraction(), limit); }
};

struct Random {
    static constexpr uint64_t multiplier = 0x690379B2B2E3D431ull;
    static constexpr uint64_t increment = 0x508EBDu;

    uint64_t initial;
    uint64_t state;

    constexpr explicit Random(uint32_t seed) : initial(seed), state(seed) {}
    constexpr void reset() { state = initial; }
    static constexpr Draw advance(uint64_t state) { return {state * multiplier + increment}; }
    constexpr Draw next() {
        const Draw draw = advance(state);
        state = draw.state;
        return draw;
    }
};

inline constexpr uint32_t stockCount = 32;
inline constexpr uint32_t defaultCourse = 8;
inline constexpr uint32_t customBase = 256;
inline constexpr uint32_t customCupBase = 64;
inline constexpr uint32_t noTrack = 0xFFFF;

// The first match wins when a course occurs in multiple slots.
template <class ReadCourse>
constexpr std::optional<uint32_t> findSlot(uint32_t course, ReadCourse readCourse) {
    for (uint32_t slot = 0; slot < stockCount; ++slot) {
        if (readCourse(slot) == course) return slot;
    }
    return std::nullopt;
}

template <class ReadCourse>
constexpr uint32_t courseAt(uint32_t slot, ReadCourse readCourse) {
    return slot < stockCount ? readCourse(slot) : defaultCourse;
}

constexpr bool isCustom(uint32_t track) {
    return static_cast<int32_t>(track) >= static_cast<int32_t>(customBase) && track != noTrack;
}

constexpr uint32_t trackFromList(uint32_t index, bool includeStock) {
    const uint32_t stock = includeStock ? stockCount : 0;
    return index < stock ? index : customBase + (index - stock);
}

template <class ReadCourse>
constexpr uint32_t courseIndex(uint32_t track, ReadCourse readCourse) {
    if (isCustom(track)) return track - customBase;
    return static_cast<int32_t>(track) < static_cast<int32_t>(stockCount) ? readCourse(track) : track;
}

constexpr uint32_t displayIndex(uint32_t cup) {
    if (static_cast<int32_t>(cup) >= 8) return cup - customCupBase;
    // Alternating stock cups occupy two rows of four.
    const auto rowPosition = static_cast<int32_t>(cup + 7u * (cup & 1u));
    return static_cast<uint32_t>(rowPosition / 2);
}

template <class ReadExtras>
constexpr uint32_t variantCount(uint32_t track, ReadExtras readExtras) {
    return isCustom(track) ? 1u + readExtras(track - customBase) : 1u;
}

constexpr uint32_t selectVariant(uint32_t requested, uint8_t count) { return requested < count ? requested : 0; }

struct CupSlot {
    uint32_t cup;
    uint32_t slot;
};

constexpr CupSlot cupSlot(uint32_t position, bool customOrder) {
    const uint32_t cup = static_cast<uint32_t>(static_cast<int32_t>(position) / 4);
    return {cup + (customOrder ? customCupBase : 0), position & 3u};
}
}  // namespace port::course
