#include "course_extensions.hpp"

#include <algorithm>
#include <climits>
#include <iterator>

#include "route.hpp"

namespace native::course {
namespace {

// ResourceManager::getFile on the course archive: membership, so an empty marker counts.
bool hasMember(const Archive& archive, std::string_view name) {
    const auto fold = [](char c) { return c >= 'A' && c <= 'Z' ? char(c + ('a' - 'A')) : c; };
    return std::any_of(archive.begin(), archive.end(), [&](const auto& entry) {
        return std::ranges::equal(entry.first, name, [&](char a, char b) { return fold(a) == fold(b); });
    });
}

// STGI byte 0 clamped to eight, zero when unknown (803C9D5C, 803CB008).
unsigned stageLaps(const race::CourseRoute& route) { return std::min<unsigned>(route.stage.laps, 8); }

// The current lap, treating zero as one, wrapped by a known lap count and made zero-based,
// at most 7 (803C9F08, 803CB078).
std::uint8_t zeroBasedLap(std::uint16_t current, unsigned laps) {
    unsigned lap = current ? current : 1;
    if (laps) lap = (lap - 1) % laps + 1;
    return std::uint8_t(std::min(lap, 8u) - 1);
}

// Inclusive, wrapping when the interval is reversed (803C9B94).
bool within(unsigned value, unsigned low, unsigned high) {
    return high < low ? value >= low || value <= high : value >= low && value <= high;
}

// Race progress in hundredths of a lap, below 800 (803C9FC4). Constants 1, 9 and 100 are
// 80406624, 80406628 and 8040662C, all in single precision.
unsigned progressUnits(float completion, unsigned laps) {
    float value = completion;
    if (!(value >= 1.f)) value = 1.f;  // fctiwz of NaN would also give a negative, so zero
    if (!laps && value > 9.f) value = 9.f;
    const float scaled = 100.f * (value - 1.f);
    int units = scaled < 2147483648.f ? int(scaled) : INT_MAX;
    if (units < 0) units = 0;
    if (laps) units %= int(laps * 100);
    return unsigned(std::min(units, 799));
}

// One endpoint lap plus its hundredths, capped at 100 and 799 (803C9F90).
unsigned progressEndpoint(unsigned lap, unsigned part) {
    return std::min(std::min(part, 100u) + std::min(lap, 7u) * 100, 799u);
}

}  // namespace

ObjectConditions::ObjectConditions(const race::CourseRoute& route, const Archive& course)
    : laps(stageLaps(route)), checkpoints(unsigned(std::uint16_t(route.checkpoints.size()))) {
    if (!hasMember(course, "enable.cobj")) return;
    conditions.reserve(route.objects.size());
    bool any = false;
    for (const auto& object : route.objects) {
        auto& condition = conditions.emplace_back();
        const unsigned mode = object.presence >> 3 & 7;
        if (!mode || mode == 7) continue;
        any = true;
        condition = {std::uint8_t(mode), std::uint8_t(object.presence >> 6 & 7), std::uint8_t(object.presence >> 9 & 7),
                     std::uint8_t(std::min(object.reference >> 8, 100)),
                     std::uint8_t(std::min(object.reference & 0xff, 100))};
    }
    if (!any) conditions.clear();
}

bool ObjectConditions::shows(std::size_t row, const RaceStanding& racer) const {
    if (row >= conditions.size() || !conditions[row].mode) return true;
    const auto& c = conditions[row];
    bool inside;
    if (c.mode == 2 || c.mode == 4) {
        // A course without checkpoints leaves the object on, inverted or not (803CA124).
        if (!checkpoints) return true;
        // The checkpoint's eighth of the course, truncated (803C9F60).
        const unsigned id = std::min<unsigned>(racer.checkpoint, checkpoints - 1);
        inside = within(std::min(id * 8 / checkpoints, 7u), c.low, c.high);
    } else if (c.mode == 5 || c.mode == 6) {
        // 803C9BDC compares across 800 units after capping each value at 799.
        inside = within(progressUnits(racer.completion, laps), progressEndpoint(c.low, c.lowPart),
                        progressEndpoint(c.high, c.highPart));
    } else {
        inside = within(zeroBasedLap(racer.lap, laps), c.low, c.high);
    }
    return c.mode == 3 || c.mode == 4 || c.mode == 6 ? !inside : inside;
}

ObjectPresence ObjectConditions::presence(std::span<const RaceStanding> racers, unsigned viewers,
                                          unsigned camera) const {
    ObjectPresence result;
    if (conditions.empty()) return result;
    result.rows.resize(conditions.size());
    const auto count = std::min<std::size_t>(racers.size(), 12);
    for (std::size_t row = 0; row < conditions.size(); ++row) {
        if (!conditions[row].mode) continue;
        auto& state = result.rows[row];
        bool viewer = false, viewerSees = false;
        // Racers that do not exist stay set: a query for them sees the row (803CA124).
        for (unsigned racer = 0; racer < count; ++racer) {
            const bool sees = shows(row, racers[racer]);
            if (!sees) state.seen &= std::uint16_t(~(1u << racer));
            if (viewers >> racer & 1) viewer = true, viewerSees = viewerSees || sees;
        }
        state.broad = !viewer || viewerSees;
        state.drawn = camera < count ? bool(state.seen >> camera & 1) : state.broad;
    }
    return result;
}

PathGroups::PathGroups(const race::CourseRoute& route, const Archive& course)
    : on(hasMember(course, "enable.rgrp")), laps(stageLaps(route)) {
    const auto map = [](const std::vector<race::RouteGroup>& groups, std::array<std::uint16_t, 256>& points) {
        for (std::size_t g = 0; g < groups.size() && g < 256; ++g)
            for (unsigned p = groups[g].start; p < unsigned(groups[g].start) + groups[g].count && p < 256; ++p)
                points[p] = groups[g].setting;
    };
    map(route.enemyGroups, settings[0]);
    map(route.itemGroups, settings[1]);
}

std::uint8_t PathGroups::lap(const RaceStanding& racer) const { return zeroBasedLap(racer.lap, laps); }

// 803CB324: a group with none of bits 1 to 8 never closes.
bool PathGroups::closed(Kind kind, std::uint8_t point, std::uint8_t lap) const {
    const unsigned setting = settings[kind == Kind::item][point];
    if (!(setting & 0x1fe) || lap >= 8) return false;
    const bool marked = setting & (1u << (lap + 1));
    return setting & 0x200 ? !marked : marked;
}

std::vector<std::uint8_t> PathGroups::open(Kind kind, std::span<const std::uint8_t> points, std::uint8_t lap) const {
    std::vector<std::uint8_t> result;
    if (on)
        std::copy_if(points.begin(), points.end(), std::back_inserter(result),
                     [&](std::uint8_t point) { return !closed(kind, point, lap); });
    if (result.empty()) result.assign(points.begin(), points.end());
    return result;
}

std::string indexedResource(const race::CourseRoute& route, std::size_t row, std::string_view stem,
                            std::string_view extension, const Archive& course) {
    const std::string plain(stem);
    if (stem.empty() || stem == "-" || row >= route.objects.size()) return plain;
    // 803D1FB4 counts by object ID over every earlier row.
    const auto id = route.objects[row].id;
    const auto index = std::count_if(route.objects.begin(), route.objects.begin() + std::ptrdiff_t(row),
                                     [&](const race::CourseObject& other) { return other.id == id; });
    auto digits = stem.size();
    while (digits && stem[digits - 1] >= '0' && stem[digits - 1] <= '9') --digits;
    const bool numbered = digits > 1 && digits < stem.size() && stem[digits - 1] == '_';
    const auto candidate = std::string(numbered ? stem.substr(0, digits - 1) : stem) + '_' + std::to_string(index);
    // The name buffers hold 63 characters, with and then without the extension.
    if (candidate.size() + extension.size() > 63) return plain;
    return hasMember(course, candidate + std::string(extension)) ? candidate : plain;
}

}  // namespace native::course
