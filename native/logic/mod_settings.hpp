#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

#include "license.hpp"

namespace port::mod_settings {

using license::Direction;
using license::Input;
using license::Phase;
enum class Origin { options, single };
enum class Page { grid = 0x108, detail = 0x107, items = 0x106, finished = -1 };
enum class Action { none, focus, select, back, page, tab, change, save, blocked };

struct Field {
    unsigned id{}, count{}, value{};
    constexpr unsigned label(unsigned choice) const { return (id & ~15u) + ((id % 16 + 1) << 4) + choice; }
    constexpr unsigned help(unsigned choice) const { return (id & ~15u) + ((id % 16 + 1) << 8) + choice; }
};

struct Setting {
    unsigned id{}, count{};
};

struct Category {
    unsigned label{};
    std::array<Setting, 16> radios{};
    std::array<Setting, 4> selectors{};
    constexpr unsigned radioCount() const {
        unsigned n = 0;
        while (n < radios.size() && radios[n].id) ++n;
        return n;
    }
    constexpr unsigned selectorCount() const {
        unsigned n = 0;
        while (n < selectors.size() && selectors[n].id) ++n;
        return n;
    }
};

// Grid order. Setting IDs resolve localized labels and help through the active message bank.
inline constexpr std::array<Category, 10> categories{
    {{0x62f01,  // Race
      {{{0x63000, 2},
        {0x63001, 2},
        {0x63002, 3},
        {0x63003, 2},
        {0x63004, 4},
        {0x63005, 2},
        {0x64000, 2},
        {0x64001, 2},
        {0x64002, 2},
        {0x64003, 3},
        {0x64004, 2},
        {0x64005, 2},
        {0x6a003, 2},
        {0x66004, 2},
        {0x6a002, 2},
        {0x6a005, 2}}},
      {{{0x69a02, 4}, {0x69a01, 6}}}},
     // Menu
     {0x62f03, {{{0x65000, 2}, {0x65001, 2}}}, {{{0x65a00, 5}, {0x65a01, 12}}}},
     // Sound
     {0x62f05, {{{0x67000, 2}, {0x67001, 3}, {0x67002, 2}, {0x67003, 2}}}},
     // Battle
     {0x62f06, {{{0x68000, 2}, {0x68001, 2}}}},
     // Online TT
     {0x62f09, {{{0x6b001, 2}, {0x6b002, 2}, {0x6b003, 2}, {0x6b004, 2}}}},
     // Knockout
     {0x62f0a,
      {{{0x6c000, 3}, {0x6c001, 2}, {0x6c002, 2}}},
      {{{0x6ca03, 4}, {0x6ca00, 4}, {0x6ca01, 5}, {0x6ca02, 7}}}},
     // Royale
     {0x62f0e, {{{0x70000, 2}, {0x6a005, 2}}}, {{{0x70a00, 4}, {0x70a01, 3}}}},
     // Extended Team
     {0x62f0b, {{{0x6d000, 2}, {0x6d001, 2}}}, {{{0x6da00, 4}}}},
     // Miscellaneous
     {0x62f0c, {{{0x6e000, 2}}}, {{{0x6ea00, 13}}}},
     // Items
     {0x62f0d}}};

struct Settings {
    std::array<std::array<std::uint8_t, 16>, 9> radio{};
    std::array<std::array<std::uint8_t, 4>, 9> selector{};
    std::uint32_t items = 0x7ffff;

    constexpr Field lookup(unsigned id) const {
        if (!id) return {};
        for (unsigned c = 0; c < radio.size(); ++c) {
            const auto& group = categories[c];
            for (unsigned i = 0; i < group.radios.size(); ++i) {
                const auto& setting = group.radios[i];
                if (setting.id == id) return {id, setting.count, radio[c][i]};
            }
            for (unsigned i = 0; i < group.selectors.size(); ++i) {
                const auto& setting = group.selectors[i];
                if (setting.id == id) return {id, setting.count, selector[c][i]};
            }
        }
        return {};
    }
};

struct Flow {
    Origin origin = Origin::options;
    Page page = Page::finished;
    Phase phase = Phase::finished;
    unsigned elapsed{}, frame{}, focus{}, category{}, tab{}, delay{};
    int cursor = -1;
    bool pending{}, reverse{}, backPressed{}, changed{}, chosen{};
    Settings settings{};
    // A nonzero value can be supplied for deterministic item randomization.
    std::uint32_t randomSeed{};

    void enter(Origin source, bool newSection = false);
    Action step(Input input);
    constexpr bool fast() const { return fastNavigation; }
    constexpr bool finished() const { return page == Page::finished; }
    constexpr bool ready() const { return phase == Phase::active && !pending; }
    constexpr unsigned gridCount() const { return origin == Origin::single ? 11 : 10; }
    constexpr unsigned gridLabel(unsigned i) const {
        return i < categories.size() ? categories[i].label : i == 10 ? 0x83360 : 0;
    }
    constexpr unsigned heading() const {
        return page == Page::grid     ? 0x2f20
               : page == Page::detail ? gridLabel(category) + 31
               : page == Page::items  ? 0x62f0d
                                      : 0;
    }
    constexpr unsigned help() const {
        if (page == Page::grid) return focus < 10 ? gridLabel(focus) + 16 : 0x2f10;
        if (page == Page::items) return 0;
        if (page == Page::detail && focus >= 3 && focus < 9 && cursor >= 0)
            return radio(focus - 3).help(unsigned(cursor));
        if (page == Page::detail && focus >= 9 && focus <= 10) {
            auto field = selector(focus - 9);
            return field.help(field.value);
        }
        return 0x2f10;
    }
    constexpr unsigned tabCount() const {
        if (page != Page::detail) return 1;
        const auto& group = categories[category];
        return std::max((group.radioCount() + 5) / 6, (group.selectorCount() + 1) / 2);
    }
    constexpr unsigned radioCount() const {
        if (page != Page::detail) return 0;
        const auto n = categories[category].radioCount();
        return std::min(6u, n - std::min(n, tab * 6));
    }
    constexpr unsigned selectorCount() const {
        if (page != Page::detail) return 0;
        const auto n = categories[category].selectorCount();
        return std::min(2u, n - std::min(n, tab * 2));
    }
    constexpr Field radio(unsigned i) const {
        if (i >= radioCount()) return {};
        auto k = i + tab * 6;
        auto field = categories[category].radios[k];
        return {field.id, field.count, settings.radio[category][k]};
    }
    constexpr Field selector(unsigned i) const {
        if (i >= selectorCount()) return {};
        auto k = i + tab * 2;
        auto field = categories[category].selectors[k];
        return {field.id, field.count, settings.selector[category][k]};
    }
    constexpr bool enabled(unsigned i) const { return i < 19 && (settings.items & (1u << i)); }

private:
    license::Buttons buttons{};
    int horizontal{};
    unsigned repeatAge{};
    Page target = Page::finished;
    bool refocus{}, visitedGrid{}, visitedDetail{}, fastNavigation{};
    std::array<unsigned, 2> selectorReady{};
    Action update(Input input);
    void activate(Page next);
    Action leave(Page next, Action action);
    unsigned navigate(Direction direction) const;
    Action updateDetail(license::Edges edges);
    Action updateItems(license::Edges edges);
    Action updateGrid(license::Edges edges);
};
}  // namespace port::mod_settings
