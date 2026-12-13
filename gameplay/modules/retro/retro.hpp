#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <optional>

namespace port::retro {

using std::uint8_t;
using std::uint16_t;
using std::uint32_t;

inline constexpr uint32_t playerLimit = 12;

struct CollisionEffect {
    uint32_t value{};

    constexpr void clear() { value = 0; }
};

struct DriftState {
    static constexpr uint32_t active = 0x10000000;
    static constexpr uint32_t manual = 0x2000;
    static constexpr uint32_t drift = 0x10;
    static constexpr uint32_t cancel = 0x84;

    uint32_t input{};
    uint32_t flags{};

    constexpr uint32_t filtered(uint32_t mode, bool bypass) const {
        if (bypass || mode == 2) return flags;
        if (mode == 0 || !(input & active)) return 0;
        return flags;
    }

    constexpr bool applyManual(bool bypass) {
        if (bypass || !(flags & manual)) return false;
        flags |= drift;
        return true;
    }

    constexpr bool cancelFromInput(bool bypass) {
        if (bypass || !(input & cancel)) return false;
        input &= ~active;
        flags &= ~drift;
        return true;
    }

    struct AutoDrift {
        bool wasDrifting;
        bool reset;
        bool drifting;
    };

    constexpr AutoDrift autoDrift(bool bypass) const {
        const bool wasDrifting = (flags & drift) != 0;
        return {wasDrifting, !bypass, bypass && wasDrifting};
    }
};

enum class Teams { stock, custom };

constexpr Teams teamMode(uint32_t settings, bool hasRoster) {
    return hasRoster && (settings & 0x100000) ? Teams::custom : Teams::stock;
}

constexpr uint32_t unassigned(Teams mode) {
    return mode == Teams::custom ? 6 : 2;
}

constexpr bool teammates(Teams mode, uint32_t first, uint32_t second) {
    return first != unassigned(mode) && first == second;
}

// Roster order need not match the player indices. The first occurrence wins.
constexpr uint32_t rosterIndex(uint32_t player, auto playerAt) {
    for (uint32_t i = 0; i < playerLimit; ++i)
        if (playerAt(i) == player) return i;
    return playerLimit;
}

struct HeldItems {
    uint32_t kind = 16;
    uint32_t item = 20;
    uint32_t mode = 4;
    std::array<bool, 3> occupied{};
    uint32_t count{};
    uint32_t timer{};

    constexpr bool canUse() const {
        if (!mode) return true;
        if (!count || count > occupied.size()) return false;
        for (uint32_t i = 0; i < count; ++i)
            if (!occupied[i]) return false;
        return true;
    }
};

// Some queue views alias their metadata, so the size can change after a write.
constexpr void rotateQueue(auto size, auto read, auto write) {
    if (size() <= 1) return;
    const auto first = read(0u);
    for (uint32_t i = 0;; ++i) {
        const uint32_t last = size() - 1;
        if (i >= last) {
            write(last, first);
            return;
        }
        write(i, read(i + 1));
    }
}

constexpr bool excludedFromRoulette(uint32_t item) {
    return item == 7 || item == 8 || item == 12 || item == 13 || item == 15;
}

constexpr uint32_t itemSlotRow(uint32_t position, uint32_t overrideRow) {
    const auto row = overrideRow ? overrideRow : position;
    return row ? row - 1 : 0;
}

struct ItemPool {
    static constexpr uint32_t all = (1u << 19) - 1;
    uint32_t mask;
    constexpr uint32_t enabled() const { return std::popcount(mask & all); }
    constexpr bool moreThanSix() const { return enabled() > 6; }
};

constexpr uint32_t roulettePosition(std::optional<uint8_t> owner, uint32_t fallback, auto positionFor) {
    if (!owner || *owner >= playerLimit) return fallback;
    return positionFor(*owner).value_or(fallback);
}

struct Inventory {
    uint32_t item{};
    uint32_t quantity{};
    uint32_t timer{};
    uint8_t option{};
    bool propertyEnabled{};
    std::array<uint8_t, 5> flags{};
    uint16_t delay{};
    std::array<uint8_t, 4> counters{};

    constexpr void assign(uint32_t id, uint32_t amount, uint8_t requestedOption, uint8_t& playerFlag) {
        *this = {};
        item = id;
        quantity = amount;
        option = playerFlag ? 0 : requestedOption;
        playerFlag = 0;
    }
};

constexpr uint32_t nextSlotTimer(uint32_t timer, uint32_t raceFlags) {
    return (raceFlags & 8) ? 0 : timer - 1;
}

struct PlayerCount {
    uint32_t requested;
    constexpr uint32_t value() const {
        const auto count = static_cast<uint8_t>(requested);
        if (count < 2) return 2;
        return count > playerLimit ? playerLimit : requested;
    }
};

constexpr PlayerCount playerCount(uint8_t settings, uint8_t configured, uint32_t fallback) {
    return {settings ? settings : configured ? configured : fallback};
}

}  // namespace port::retro
