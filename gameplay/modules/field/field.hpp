#pragma once

#include <array>
#include <cstdint>
#include <optional>

namespace port::field {

struct Inventory {
    static constexpr uint32_t noItem = 20;
    uint32_t item = noItem;
    uint32_t quantity = 0;
    std::array<uint32_t, 3> slots{};
    uint32_t timer = 0;
    uint8_t property = 0;
    std::array<uint32_t, 2> counters{};
    uint8_t flags = 0;

    void clear() { *this = {}; }

    void assign(uint32_t id, uint32_t count, uint8_t newFlags, uint8_t itemProperty) {
        // Assigning a stack leaves the three held slots intact.
        item = id;
        quantity = count;
        timer = 0;
        flags = newFlags;
        property = itemProperty;
        counters = {};
    }

    bool consume(uint32_t amount) {
        quantity -= amount;
        if (quantity != 0) return false;
        clear();
        return true;
    }
};

struct Contact {
    uint32_t types;
    uint16_t attribute;
    float depth;

    uint16_t replaceField(uint16_t value, uint32_t shift, uint16_t mask) {
        const uint16_t retained = attribute & ~mask;
        shift &= 63;
        const auto shifted = shift < 16 ? uint32_t{value} << shift : 0u;
        attribute = static_cast<uint16_t>(retained | shifted);
        return retained;
    }
};

struct Filter {
    uint32_t types;
    std::optional<uint32_t> attributes{};
};

// Keep storage lazy so unselected contacts never need their other fields decoded.
template <class Types, class Attribute, class Depth, class OnCloser>
inline std::optional<uint32_t> findClosest(int32_t count, Filter filter, double floor,
                                          Types types, Attribute attribute, Depth depth, OnCloser onCloser) {
    std::optional<uint32_t> best;
    for (int32_t i = 0; i < count; ++i) {
        if (!(types(i) & filter.types)) continue;
        if (filter.attributes && !(*filter.attributes & (1u << (attribute(i) & 31)))) continue;
        const double candidate = depth(i);
        // Strict comparison keeps the first equal hit and skips NaN.
        if (candidate > floor) {
            best = i;
            floor = candidate;
            onCloser(i);
        }
    }
    return best;
}

struct ContactList {
    static constexpr uint32_t capacity = 64;
    std::array<Contact, capacity> entries{};
    uint32_t types = 0;
    uint32_t count = 0;
    std::optional<uint32_t> selected;

    void reset() {
        types = count = 0;
        selected.reset();
    }

    // Once full, only the final entry is replaced. The mask remembers all hits.
    static constexpr uint32_t insertionIndex(uint32_t size) {
        return static_cast<int32_t>(size) < static_cast<int32_t>(capacity) ? size : capacity - 1;
    }

    void push(Contact contact) {
        types |= contact.types;
        const auto slot = insertionIndex(count);
        entries[slot] = contact;
        count = slot + 1;
    }

    const Contact* closest(Filter filter, float floor) {
        selected = findClosest(static_cast<int32_t>(count), filter, floor,
                               [&](uint32_t i) { return entries[i].types; },
                               [&](uint32_t i) { return entries[i].attribute; },
                               [&](uint32_t i) { return entries[i].depth; }, [](uint32_t) {});
        return selected ? &entries[*selected] : nullptr;
    }
};

struct GroundCell {
    uint32_t x, y, z;
};

struct GroundBlock {
    uint32_t nodeOffset;
    uint32_t leafOffset;
    uint32_t shift;

    uint32_t offset() const { return nodeOffset + leafOffset; }
};

struct GroundGrid {
    uint32_t cellShift, yShift, zShift;

    static constexpr uint32_t scaleDown(uint32_t value, uint32_t bits) {
        return (bits & 32) ? 0 : value >> (bits & 31);
    }
    static constexpr uint32_t scaleUp(uint32_t value, uint32_t bits) {
        return (bits & 32) ? 0 : value << (bits & 31);
    }

    // Links in a course octree are byte offsets relative to their own node.
    // The root is a packed grid, and each child consumes one bit per axis.
    template <class ReadLink>
    GroundBlock lookup(GroundCell cell, ReadLink readLink) const {
        uint32_t shift = cellShift;
        uint32_t index = scaleDown(cell.x, shift) | scaleUp(scaleDown(cell.y, shift), yShift)
                         | scaleUp(scaleDown(cell.z, shift), zShift);
        uint32_t node = 0;
        for (;;) {
            const uint32_t link = readLink(node + index * 4);
            if (link & 0x80000000u) return {node, link & 0x7fffffffu, shift};
            node += link;
            --shift;
            index = (scaleDown(cell.x, shift) & 1) | ((scaleDown(cell.y, shift) & 1) << 1)
                    | ((scaleDown(cell.z, shift) & 1) << 2);
        }
    }
};

}  // namespace port::field
