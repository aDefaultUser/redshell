#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>

namespace native::course {

using Position3 = std::array<float, 3>;

// Mushroom Gorge's mushrooms: 501 kinoko_ud rises and falls, 502 kinoko_bend sways about its Z
// axis and 506 kinoko_nm stays put. Each update follows ObjKinokoUd and ObjKinokoBend
// (0x80807A54, 0x80807C98) on the object's own update counter.
struct KinokoCollision {
    std::uint16_t objectId{};
    std::span<const std::uint8_t> kcl;
    Position3 position{}, rotationDegrees{}, scale{1, 1, 1};
    std::array<std::int16_t, 8> settings{};
    std::uint16_t row{0xffff};  // course route object, for its presence
};

bool isKinoko(std::uint16_t objectId);
// The collision file: "%s.kcl" of the object's resource name (0x8081AA58), chosen by setting 0.
std::string kinokoCollisionFile(std::uint16_t objectId, std::int16_t firstSetting);

// A drivable object's collision frame as Field::ObjColManager keeps it (0x8081AD6C): the EGG makeRT
// matrix of its pose and the PSMTXInverse of that, row major 3x4. Queries go into the object with
// PSMTXMultVec and results come back with PSMTXMultVecSR, each in the paired-single order.
struct ObjectFrame {
    std::array<float, 12> matrix{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}, inverse{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};

    static std::array<float, 12> makeRT(const Position3& radians, const Position3& position);
    // EGG::Matrix34f::calcRPY (0x8022FB04): the radians makeRT would rebuild the rotation from.
    static Position3 calcRPY(const std::array<float, 12>& matrix);
    static std::array<float, 12> invert(const std::array<float, 12>&);
    static ObjectFrame make(const Position3& radians, const Position3& position);
    Position3 toLocal(const Position3&) const;
    Position3 rotate(const Position3&) const;
    // EGG::Matrix34f::multVector33 (0x8059A4F8): x' = (m00 x + m01 y) + m02 z, each step rounded.
    static Position3 multVector33(const std::array<float, 12>&, const Position3&);
};

// One mushroom's pose after a number of object updates. The collision matrix is EGG makeRT of
// radians and position, without scale, and the collision manager takes the KMP Y scale. The
// static reading of the moving kinds' scale hook (vtable +0x124) suggested 1 instead, but Retro
// 41/1's 1.1-scaled kinoko_bend matches its recording only with the KMP scale.
class KinokoMotion {
public:
    explicit KinokoMotion(const KinokoCollision&);
    void update();
    Position3 position() const { return position_; }
    Position3 radians() const { return radians_; }
    float collisionScale() const { return collisionScale_; }

private:
    std::uint16_t id;
    Position3 position_, radians_, base, baseRadians;
    float collisionScale_{1};
    // kinoko_ud: counter, hold, period, hold length, rise; kinoko_bend: counter, period.
    std::int16_t counter{}, hold{}, period{}, holdLength{}, rise{};
    float rate{}, sway{};
};

}  // namespace native::course
