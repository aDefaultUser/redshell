// Checks of the timed course objects that need no course data: falling pieces, bulldozers,
// rings, the quicksand surface, the movement vectors they hand their collision and the guards for
// zero cycles.
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "analytic_floors.hpp"
#include "course_platforms.hpp"
#include "kinoko.hpp"
#include "moving_objects.hpp"
#include "table_trig.hpp"
#include "timed_objects.hpp"

using namespace native::course;

namespace {

int failures = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

bool near(float a, float b, float tolerance) { return std::abs(a - b) <= tolerance; }

void fallingPieces() {
    // A measured Retro placement: every pair 67 and 0, setting 7 is 30.
    const std::array<std::uint16_t, 8> settings{0, 67, 0, 67, 0, 67, 0, 30};
    const FallingPiece piece({0, .1f, 0}, {}, {1, 1, 1}, settings, {2, 0});
    check(piece.phase(4019) == FallingPiece::Phase::intact, "piece intact before 4020");
    check(piece.phase(4020) == FallingPiece::Phase::level, "zero shake goes straight to level");
    check(piece.phase(4051) == FallingPiece::Phase::falling, "falling at 4051");
    check(piece.pose(4051).position[1] == .1f, "no drop on the first falling update");
    check(near(piece.pose(4052).position[1], .1f - 10, 1e-5f), "ten units on the next");
    check(piece.phase(4051 + 900) == FallingPiece::Phase::fallen, "fallen after 900 updates");
    check(near(piece.pose(6000).position[1], .1f - 9000, 1e-2f), "fallen 9000 below");
    check(piece.collisionPose(0).position[1] == .1f, "intact collision at the placement");
    check(near(piece.collisionPose(6000).position[1], .1f - 8990, 1e-2f), "fallen collision keeps the last fall");

    // The class picks the timing pair, and course slot 0x21 forces the default pair.
    const std::array<std::uint16_t, 8> classes{0, 1, 2, 3, 4, 5, 6, 0};
    check(FallingPiece({}, {}, {1, 1, 1}, classes, {2, 0}).phase(59) == FallingPiece::Phase::intact &&
              FallingPiece({}, {}, {1, 1, 1}, classes, {2, 0}).phase(60) == FallingPiece::Phase::shaking,
          "150cc reads settings 1 and 2");
    check(FallingPiece({}, {}, {1, 1, 1}, classes, {1, 0}).phase(180) == FallingPiece::Phase::shaking &&
              FallingPiece({}, {}, {1, 1, 1}, classes, {1, 0}).phase(179) == FallingPiece::Phase::intact,
          "100cc reads settings 3 and 4");
    check(FallingPiece({}, {}, {1, 1, 1}, classes, {0, 0}).phase(300) == FallingPiece::Phase::shaking,
          "50cc reads settings 5 and 6");
    check(FallingPiece({}, {}, {1, 1, 1}, classes, {0, 0x21}).phase(60) == FallingPiece::Phase::shaking,
          "course 0x21 keeps settings 1 and 2");

    // The shake: +5, +10, +15, +20, -5, -10, -15, -20 from the start of the phase.
    const FallingPiece shaking({}, {}, {1, 1, 1}, classes, {2, 0});
    const float expected[8]{5, 10, 15, 20, -5, -10, -15, -20};
    bool steps = true;
    for (int i = 0; i < 16; ++i) steps = steps && shaking.pose(60 + i).position[1] == expected[i % 8];
    check(steps, "shake steps");
    check(shaking.name() == "VolcanoPiece0", "model and file stem");
}

void pieceRotation() {
    // Atan2FIdx: the octant offsets, and a table row at a ratio of a quarter.
    check(trig::atan2Index(0, 0) == 0 && trig::atan2Index(0, 1) == 0 && trig::atan2Index(1, 1) == 32 &&
              trig::atan2Index(1, 0) == 64 && trig::atan2Index(0, -1) == 128 && trig::atan2Index(-1, 0) == -64 &&
              trig::atan2Index(-1, -1) == -96 && trig::atan2Index(1, -1) == 96 && trig::atan2Index(-1, 1) == -32,
          "arctangent octants");
    check(trig::atan2Index(.25f, 1) == 0x1.3f670cp+3f && trig::atan2Index(1, .25f) == 64 - 0x1.3f670cp+3f,
          "arctangent table row 8");
    // calcRPY takes makeRT's angles back to within the table's error, and near a pitch of 90
    // degrees it gives no roll.
    const auto back = ObjectFrame::calcRPY(ObjectFrame::makeRT({.3f, -.4f, 1.2f}, {}));
    check(near(back[0], .3f, 1e-3f) && near(back[1], -.4f, 1e-3f) && near(back[2], 1.2f, 1e-3f), "calcRPY round trip");
    const auto steep = ObjectFrame::calcRPY(ObjectFrame::makeRT({.3f, 1.5707963f, .2f}, {}));
    check(steep[0] == 0 && steep[1] == 0x1.921fb6p+0f, "calcRPY at the pole");

    // A yaw of 250 comes back as roll and yaw 180 and pitch near -70, and drifts until it
    // settles after 302 rounds at a sine of 0.9329999685, as Retro 57/2's recorded wall normals
    // show it.
    const FallingPiece piece({}, {0, 250, 0}, {1, 1, 1}, {}, {});
    PieceRotation rotation(piece.placement().radians);
    check(rotation.after(0) == piece.placement().radians, "no rounds keep the placement");
    const auto first = rotation.after(1);
    check(first[0] == 0x1.921fb6p+1f && first[2] == 0x1.921fb6p+1f && first[1] == -0x1.38b9f6p+0f, "first round");
    check(rotation.after(301)[1] == -0x1.33e198p+0f, "still drifting at 301");
    const auto settled = rotation.after(302);
    check(settled[1] == -0x1.33e196p+0f && ObjectFrame::makeRT(settled, {})[2] == -0x1.ddb22cp-1f, "settled at 302");
    check(rotation.after(100000) == settled && rotation.after(100000) == settled, "settled rounds keep it");
    check(rotation.after(1) == first && rotation.after(302) == settled, "earlier counts replay from the placement");

    // The rounds behind the collision: none intact, the update's while moving, and the last
    // falling update's once fallen (falling ends at timer 4950 for these settings).
    const FallingPiece timed({}, {0, 250, 0}, {1, 1, 1}, {0, 67, 0, 67, 0, 67, 0, 30}, {2, 0});
    check(timed.collisionRounds({5000, 4019}) == 0, "intact collision has no rounds");
    check(timed.collisionRounds({5000, 4030}) == 5000, "moving collision has the update's rounds");
    check(timed.collisionRounds({6000, 5000}) == 5950 && timed.collisionRounds({7000, 6000}) == 5950,
          "fallen collision keeps the last falling update's");
}

void bulldozers() {
    // Measured placements: range 1300, travel 480, hold 240.
    const auto left = MovingObject::make(504, {100, 0, 0}, {}, {.7f, .7f, .7f}, {0, 1300, 480, 0, 240, 0, 0, 0});
    const auto right = MovingObject::make(505, {100, 0, 0}, {}, {.7f, .7f, .7f}, {0, 1300, 480, 0, 240, 0, 0, 0});
    check(left.size() == 1 && right.size() == 1, "one machine each");
    check(near(left[0].pose(0).position[0], 1400, .5f), "left pushes out the full range at phase zero");
    check(near(right[0].pose(0).position[0], -1200, .5f), "right pushes the other way");
    check(near(left[0].pose(120).position[0], 100 + 650, .5f), "half way home a quarter in");
    check(near(left[0].pose(300).position[0], 100, .5f), "home through the first hold");
    check(near(left[0].pose(600).position[0], 100 + 650, .5f), "half way out again");
    check(near(left[0].pose(959).position[0], 1400, .5f), "out through the last hold");
    check(left[0].pose(0).scale == .7f, "collision at the route's Y scale");
    // A hold of minus half the travel leaves a zero cycle: the counter stays whole.
    const auto zero = MovingObject::make(504, {}, {}, {1, 1, 1}, {0, 100, 480, 0, std::uint16_t(-240), 0, 0, 0});
    check(std::isfinite(zero[0].pose(1000).position[0]), "zero cycle stays finite");
}

void rings() {
    // A measured Retro ring placement: 41 s delay, 7 s shake, no wait.
    const auto ring = MovingObject::make(529, {0, 0, 0}, {}, {1, 1, 1}, {1, 41, 7, 0, 0, 0, 0, 0});
    check(ring.size() == 1 && MovingObject::collisionFile(529, 1) == "rm_ring1.kcl", "ring file");
    const auto at = [&](std::uint32_t updates) { return ring[0].pose(ObjectClock{updates, 0}); };
    check(at(2883).position[1] == 0, "still until the drop");
    check(near(at(2884).position[1], -.1f, 1e-6f), "first drop step");
    check(near(at(2885).position[1], -.3f, 1e-5f), "drops 0.1 times the count");
    std::uint32_t removed = 0;
    for (std::uint32_t u = 2883; u < 4000 && !removed; ++u)
        if (at(u).removed) removed = u;
    check(removed > 2883 + 440 && removed < 2883 + 460, "removed once below -10000");
    check(at(removed - 1).position[1] < -10000 && !at(removed - 1).removed, "drawn below -10000 for one update");
    // A zero delay never starts.
    const auto still = MovingObject::make(529, {0, 5, 0}, {}, {1, 1, 1}, {1, 0, 7, 0, 0, 0, 0, 0});
    check(still[0].pose(ObjectClock{100000, 0}).position[1] == 5 && !still[0].pose(ObjectClock{100000, 0}).removed,
          "zero delay stays");
}

void quicksand() {
    const AnalyticFloors::Placement sand{AnalyticFloors::quicksandId, {0, 10000, 0}};
    const float pi = 3.14159265f, center = 10000 - 360 * 2 * pi;
    auto hit = AnalyticFloors::contact(sand, {0, center + 50, 0}, 100, AnalyticFloors::Contact{}.type | 1u << 1, 0);
    check(hit.type == 1u << 2 && near(hit.depth, 50, .05f), "center is type 2 before the timer runs");
    hit = AnalyticFloors::contact(sand, {0, center + 50, 0}, 100, 1u << 1, 5);
    check(hit.type == 1u << 16 && hit.attribute == (16 | 6 << 5), "center hole once the timer runs");
    const float q = 2 * pi - pi * 10000 / 9500;
    hit = AnalyticFloors::contact(sand, {5000, 10000 - 360 * q + 50, 0}, 100, 0x00400800, 100);
    check(hit.type == 1u << 1 && near(hit.depth, 50, .05f) && hit.normal[1] == 1 && hit.push[1] == hit.depth,
          "outer sand for any floor query");
    check(!AnalyticFloors::contact(sand, {9600, 0, 0}, 100, ~0u, 100).type, "outside the radius");
    check(!AnalyticFloors::contact(sand, {5000, 10000 - 360 * q + 50, 0}, 100, 1u << 31, 100).type,
          "mask without floors");
    check(!AnalyticFloors::posed(AnalyticFloors::quicksandId), "quicksand has no joints to draw");
}

void walls() {
    // A zero cycle and zero travel (hold 0, speed larger than the distance) stay finite.
    const auto wall = MovingObject::make(203, {}, {}, {1, 1, 1}, {0, 0, 1000, 500, 0, 0, 0, 0});
    check(wall.size() == 1 && std::isfinite(wall[0].pose(12345).position[2]), "zero cycle wall");
    // Haunted Woods: a negative second hold read as unsigned keeps the far end.
    const auto held = MovingObject::make(203, {}, {90, 90, 0}, {1, 1, 1},
                                         {1, std::uint16_t(-4370), 100, 2650, 3860, 0, 0, 0});
    check(near(held[0].pose(3860 + 100).position[1], 2650, .5f) &&
              near(held[0].pose(3860 + 100000).position[1], 2650, .5f),
          "unsigned hold stays raised");
    const auto pole = MovingObject::make(509, {}, {}, {1, 1, 1}, {std::uint16_t(-540), 0, 3, 0, 0, 0, 0, 0});
    check(pole.size() == 1 && std::isfinite(pole[0].pose(5000).scale), "zero cycle pole");
}

// Each moving object hands its collision the change of position over the update; the roulette
// and the quicksand compute theirs from the query.
void movements() {
    const std::array<std::uint16_t, 8> settings{0, 67, 0, 67, 0, 67, 0, 30};
    const FallingPiece piece({0, .1f, 0}, {}, {1, 1, 1}, settings, {2, 0});
    check(piece.movement(4019) == Position3{}, "intact piece hands none");
    check(piece.movement(4051) == Position3{}, "no step on the first falling update");
    check(piece.movement(4052) == Position3{0, -10, 0}, "falls ten an update");
    check(piece.movement(6000) == Position3{0, -10, 0}, "a fallen piece keeps the last step");
    const std::array<std::uint16_t, 8> classes{0, 1, 2, 3, 4, 5, 6, 0};
    const FallingPiece shaking({}, {}, {1, 1, 1}, classes, {2, 0});
    check(shaking.movement(60) == Position3{0, 5, 0} && shaking.movement(64) == Position3{0, -25, 0},
          "shake steps as movement");

    const auto dozer = MovingObject::make(504, {100, 0, 0}, {}, {.7f, .7f, .7f}, {0, 1300, 480, 0, 240, 0, 0, 0});
    const auto dozerAt = [&](std::int32_t timer) { return dozer[0].movement({std::uint32_t(timer + 172), timer}); };
    const float step = dozer[0].pose(120).position[0] - dozer[0].pose(119).position[0];
    check(dozerAt(0) == Position3{} && dozerAt(120) == Position3{step, 0, 0} && step < 0, "bulldozer moves along X");
    check(dozerAt(300) == Position3{}, "bulldozer holds still");

    const auto ring = MovingObject::make(529, {}, {}, {1, 1, 1}, {1, 41, 7, 0, 0, 0, 0, 0});
    check(ring[0].movement({2883, 0}) == Position3{} && near(ring[0].movement({2885, 0})[1], -.2f, 1e-6f),
          "ring drops by its count");

    const auto wall = MovingObject::make(203, {}, {90, 90, 0}, {1, 1, 1}, {1, 1, 100, 2650, 3860, 0, 0, 0});
    const auto wallAt = [&](std::int32_t timer) { return wall[0].movement({std::uint32_t(timer + 172), timer}); };
    // 2650 at 100 an update is a whole 26 updates of travel, so each step is 2650 / 26.
    check(wallAt(3000) == Position3{} && near(wallAt(3870)[1], 2650.f / 26, .01f), "wall slides at its step");

    const auto steps = MovingObject::make(606, {}, {}, {1, 1, 1}, {0, 100, 10, 100, 20, 100, 0, 0});
    check(steps[0].movement({500, 300}) == *steps[0].surfaceVelocity(300), "escalator hands its surface velocity");

    const auto roulette = MovingObject::make(518, {}, {}, {1, 1, 1}, {});
    check(roulette[0].movement({500, 300}) == Position3{}, "roulette hands its collision none");
    const auto turn = roulette[0].turnMovement({1000, 50, 0});
    check(turn[1] == 0 && near(turn[2], -2, 1e-3f) && near(turn[0], 0, 1e-2f), "roulette turns positive about Y");
    check(near(std::hypot(1000 + turn[0], turn[2]), 1000, 1e-3f), "roulette keeps the radius");
    check(roulette[0].turnMovement({0, 0, 0}) == Position3{}, "roulette center stays");

    const AnalyticFloors::Placement sand{AnalyticFloors::quicksandId, {0, 10000, 0}};
    const float pi = 3.14159265f;
    const auto sandAt = [&](float x, std::int32_t timer) {
        // A sphere 350 into the calm surface reaches the sand in every state.
        const float q = 2 * pi - pi * (2 * x) / 9500;
        return AnalyticFloors::contact(sand, {x, 10000 - 360 * q + 50 - 300, 0}, 400, 1u << 1, timer);
    };
    const auto sinking = sandAt(5000, 100);
    check(sinking.movement && near((*sinking.movement)[0], -5.2f, 1e-4f) && !(sinking.attribute & 0x2000),
          "sinking pulls inward, not trickable");
    const auto rising = sandAt(5000, 1205);
    check(rising.movement && near((*rising.movement)[1], (10 - 5 / 120.f) * 26000 / 5000, 1e-3f) &&
              (*rising.movement)[0] == 0 && (rising.attribute & 0x2000),
          "the wave's first updates push straight up, trickable");
    const auto wave = sandAt(5000, 1300);
    check(wave.movement && near((*wave.movement)[0], (10 - 100 / 120.f) * 26000 / 5000, 1e-3f),
          "the wave pushes outward");
    const auto calm = sandAt(5000, 2060);
    check(calm.movement && near((*calm.movement)[0], -.5f * 26000 / 5000, 1e-4f), "calm eases back");
    check(near((*sandAt(1000, 100).movement)[0], -26000.f / 3000, 1e-3f), "near the center the reach stops at 3000");

    const auto rock = Platform::make(503, {0, 0, 0}, {0, 90, 0}, {1, 1, 1}, {0, 300, 500, 0, 200, 100, 0, 0});
    const ObjectClock now{400, 230}, before{399, 229};
    const auto a = rock->position(now), b = rock->position(before), moved = rock->movement(now);
    check(moved == Position3{a[0] - b[0], a[1] - b[1], a[2] - b[2]} && moved != Position3{}, "rock hands its step");
    // Turned a quarter about Y, the rock's sweep along its Z runs along course X.
    check(std::abs(a[2]) < 1e-2f && std::abs(a[0]) > 1, "rock sweep follows the route rotation");
}

}  // namespace

int main() {
    fallingPieces();
    pieceRotation();
    bulldozers();
    rings();
    quicksand();
    walls();
    movements();
    if (failures) return EXIT_FAILURE;
    std::printf("timed objects: all checks passed\n");
}
