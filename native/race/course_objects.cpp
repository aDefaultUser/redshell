#include "course_objects.hpp"

#include <algorithm>
#include <cctype>
#include <string_view>

#include "course_assets.hpp"
#include "course_extensions.hpp"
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

std::string lowered(std::string text) {
    for (auto& c : text) c = char(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

}  // namespace

CourseObjects loadCourseObjects(const CourseAssets& assets, const race::CourseRoute& route, bool retro,
                                RaceSettings race) {
    CourseObjects objects;
    for (std::size_t index = 0; index < route.objects.size(); ++index) {
        const auto& object = route.objects[index];
        if (!(object.presence & 1)) continue;
        const auto row = std::uint16_t(index);
        // A "name.kcl" file, or the indexed one of this placement when the archive has it.
        const auto collision = [&](const std::string& name) {
            if (!retro || !name.ends_with(".kcl")) return member(assets, name);
            const auto stem = std::string_view(name).substr(0, name.size() - 4);
            return member(assets, indexedResource(route, index, stem, ".kcl", assets.members) + ".kcl");
        };
        // Each level object registers itself with the object director, so the last one counts.
        if (auto sea = SeaLevel::make(object)) {
            objects.sea = sea;
            continue;
        }
        const auto position = point(object.position), rotation = point(object.rotation), scale = point(object.scale);
        if (object.id == FallingPiece::objectId) {
            // The intact file of the piece's own number, then its optional "b" and "c" files
            // (0x80817F6C).
            FallingPieceCollision piece{{position, rotation, scale, object.settings, race}, {}, row};
            const auto stem = lowered(piece.piece.name());
            piece.kcl = {collision(stem + ".kcl"), member(assets, stem + "b.kcl"), member(assets, stem + "c.kcl")};
            objects.pieces.push_back(piece);
        } else if (const auto name = objectCollisionFile(object.id); !name.empty()) {
            if (const auto file = collision(name); !file.empty())
                objects.fixed.push_back({file, position, rotation, scale, row});
        } else if (object.id == BridgeCollision::objectId) {
            // A tilting bridge needs all three of its collision files.
            BridgeCollision bridge{.position = position, .rotationDegrees = rotation, .row = row};
            bool complete = true;
            for (unsigned i = 0; i < bridge.kcl.size(); ++i) {
                bridge.kcl[i] = member(assets, BridgeCollision::files[i]);
                complete = complete && !bridge.kcl[i].empty();
            }
            for (unsigned i = 0; i < bridge.settings.size(); ++i) bridge.settings[i] = std::int16_t(object.settings[i]);
            if (complete) objects.bridges.push_back(bridge);
        } else if (const auto platform = Platform::make(object.id, position, rotation, scale, object.settings)) {
            const auto name = platform->collisionFile();
            const auto file = name.empty() ? std::span<const std::uint8_t>{} : collision(name);
            if (name.empty() || !file.empty()) objects.platforms.push_back({*platform, file, row});
        } else if (isKinoko(object.id)) {
            const auto file = collision(kinokoCollisionFile(object.id, std::int16_t(object.settings[0])));
            if (file.empty()) continue;
            KinokoCollision mushroom{object.id, file, position, rotation, scale, {}, row};
            for (unsigned i = 0; i < mushroom.settings.size(); ++i) mushroom.settings[i] = std::int16_t(object.settings[i]);
            objects.kinoko.push_back(mushroom);
        } else if (AnalyticFloors::covers(object.id)) {
            objects.analytic.push_back({object.id, position, row});
        } else if (Belts::isBelt(object.id)) {
            objects.belts.push_back({object.id, position, object.settings});
        } else if (MovingObject::covers(object.id)) {
            const auto file = collision(MovingObject::collisionFile(object.id, std::int16_t(object.settings[0])));
            if (file.empty()) continue;
            for (const auto& moving : MovingObject::make(object.id, position, rotation, scale, object.settings))
                objects.moving.push_back({moving, file, row});
        }
    }
    return objects;
}

}  // namespace native::course
