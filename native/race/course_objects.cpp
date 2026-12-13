#include "course_objects.hpp"

#include <algorithm>
#include <cctype>
#include <string_view>

#include "course_assets.hpp"
#include "route.hpp"

namespace native::course {
namespace {

Position3 point(race::Vec3 v) { return {v.x, v.y, v.z}; }

// A course archive member by its lower-case name, matched without case.
std::span<const std::uint8_t> member(const CourseAssets& assets, std::string_view name) {
    const auto lower = [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == b; };
    const auto file = std::find_if(assets.members.begin(), assets.members.end(),
                                   [&](const auto& entry) { return std::ranges::equal(entry.first, name, lower); });
    if (file == assets.members.end()) return {};
    return file->second;
}

}  // namespace

CourseObjects loadCourseObjects(const CourseAssets& assets, const race::CourseRoute& route) {
    CourseObjects objects;
    for (const auto& object : route.objects) {
        if (!(object.presence & 1)) continue;
        const auto position = point(object.position), rotation = point(object.rotation), scale = point(object.scale);
        if (const auto name = objectCollisionFile(object.id, object.settings[0]); !name.empty()) {
            if (const auto file = member(assets, name); !file.empty())
                objects.fixed.push_back({file, position, rotation, scale});
        } else if (object.id == BridgeCollision::objectId) {
            // A tilting bridge needs all three of its collision files.
            BridgeCollision bridge{.position = position, .rotationDegrees = rotation};
            bool complete = true;
            for (unsigned i = 0; i < bridge.kcl.size(); ++i) {
                bridge.kcl[i] = member(assets, BridgeCollision::files[i]);
                complete = complete && !bridge.kcl[i].empty();
            }
            for (unsigned i = 0; i < bridge.settings.size(); ++i) bridge.settings[i] = std::int16_t(object.settings[i]);
            if (complete) objects.bridges.push_back(bridge);
        } else if (const auto platform = Platform::make(object.id, position, rotation, scale, object.settings)) {
            const auto name = platform->collisionFile();
            const auto file = name.empty() ? std::span<const std::uint8_t>{} : member(assets, name);
            if (name.empty() || !file.empty()) objects.platforms.push_back({*platform, file});
        } else if (isKinoko(object.id)) {
            const auto file = member(assets, kinokoCollisionFile(object.id, std::int16_t(object.settings[0])));
            if (file.empty()) continue;
            KinokoCollision mushroom{object.id, file, position, rotation, scale};
            for (unsigned i = 0; i < mushroom.settings.size(); ++i) mushroom.settings[i] = std::int16_t(object.settings[i]);
            objects.kinoko.push_back(mushroom);
        } else if (AnalyticFloors::covers(object.id)) {
            objects.analytic.push_back({object.id, position});
        } else if (Belts::isBelt(object.id)) {
            objects.belts.push_back({object.id, position, object.settings});
        }
    }
    return objects;
}

}  // namespace native::course
