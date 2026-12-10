// Frame interpolation on the CPU: matrix blending, pairing draws between two frames
// and the clip-space corrections, checked against the transform unit itself.
#include <gtest/gtest.h>

#include <bit>
#include <cmath>
#include <limits>
#include <vector>

#include "gx/fifo.h"
#include "gx/interpolator.h"
#include "gx/xf.h"

using namespace redshell::gx;

namespace {

constexpr float kPi = 3.14159265f;

// A model-view matrix: rotation by `degrees` around y, then translation.
DrawMotion perspective_draw(float degrees, float tx, float ty, float tz) {
    DrawMotion d;
    d.key = 42;
    d.perspective = true;
    d.slots = 1;
    const float c = std::cos(degrees * kPi / 180), s = std::sin(degrees * kPi / 180);
    const float m[12] = {c, 0, s, tx, 0, 1, 0, ty, -s, 0, c, tz};
    std::copy(m, m + 12, d.matrices[0]);
    // GXSetProjection(perspective, near 1, far 100) and a 640x528 viewport.
    const float p[6] = {1.0f, 0.0f, 1.2f, 0.0f, -1.0f / 99.0f, -100.0f / 99.0f};
    const float v[6] = {320, -264, 16777215, 342 + 320, 342 + 264, 16777215};
    std::copy(p, p + 6, d.projection);
    std::copy(v, v + 6, d.viewport);
    const float bounds[6] = {-1, -1, -1, 1, 1, 1};
    std::copy(bounds, bounds + 6, d.bounds);
    return d;
}

DrawMotion orthographic_draw() {
    DrawMotion d = perspective_draw(0, 0, 0, 0);
    d.key = 7;
    d.perspective = false;
    return d;
}

// The EFB clip-space position of `p` under the draw's matrix `slot`, from transform_vertices().
std::array<float, 4> transform(const DrawMotion& d, const float p[3], uint32_t slot = 0) {
    Registers r;
    for (int i = 0; i < 12; ++i) r.xf_mem[i] = std::bit_cast<uint32_t>(d.matrices[slot][i]);
    for (int i = 0; i < 6; ++i) {
        r.xf[xf::kProjection + i] = std::bit_cast<uint32_t>(d.projection[i]);
        r.xf[xf::kViewport + i] = std::bit_cast<uint32_t>(d.viewport[i]);
    }
    r.xf[xf::kProjection + 6] = d.perspective ? 0 : 1;
    VertexInput in{};
    std::copy(p, p + 3, in.position);
    DrawCall call;
    call.vertices = std::span<const VertexInput>(&in, 1);
    std::vector<OutputVertex> out;
    transform_vertices(r, call, out);
    return {out[0].position[0], out[0].position[1], out[0].position[2], out[0].position[3]};
}

// What the vertex shader does: the correction applied to (x, y, 1, w), in single precision.
std::array<float, 4> corrected(const Mat4& m, const std::array<float, 4>& v) {
    const float input[4] = {v[0], v[1], 1.0f, v[3]};
    std::array<float, 4> out{};
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) out[r] += m[c * 4 + r] * input[c];
    }
    return out;
}

// Scales the upper 3x3 of matrix `slot` column by column.
void scale_axes(DrawMotion& d, float sx, float sy, float sz, uint32_t slot = 0) {
    for (int row = 0; row < 3; ++row) {
        d.matrices[slot][4 * row] *= sx;
        d.matrices[slot][4 * row + 1] *= sy;
        d.matrices[slot][4 * row + 2] *= sz;
    }
}

// Checks that the plan moves `curr`'s vertices of `slot` to where `expected` puts them.
void expect_moved_to(const MotionPlan& plan, size_t draw, const DrawMotion& curr, const DrawMotion& expected,
                     uint32_t slot = 0) {
    ASSERT_GE(plan.first[draw], 0);
    const Mat4& correction = plan.corrections[plan.first[draw] + slot];
    for (const auto& p : {std::array<float, 3>{1, 1, 0}, {-1, 0.5f, 1}, {0.25f, -1, -1}}) {
        const auto moved = corrected(correction, transform(curr, p.data(), slot));
        const auto want = transform(expected, p.data(), slot);
        for (int i = 0; i < 4; ++i) EXPECT_NEAR(moved[i], want[i], 1e-3f * std::fabs(want[3])) << "slot " << slot << " " << i;
    }
}

// A camera (the track, a key of its own) at `camera_x` and identical boxes in a row at
// `boxes` along x, all moving with the camera.
std::vector<DrawMotion> boxes_scene(float camera_x, std::initializer_list<float> boxes) {
    std::vector<DrawMotion> draws{perspective_draw(0, camera_x, 0, -20)};
    draws.back().key = 1;
    for (float x : boxes) draws.push_back(perspective_draw(0, camera_x + x, 0, -20));
    return draws;
}

}  // namespace

TEST(GxInterpolator, BlendsRotationByAngleAndTranslationLinearly) {
    const DrawMotion from = perspective_draw(0, 0, 0, -10), to = perspective_draw(40, 4, 2, -20);
    float half[12];
    interpolate_matrix(from.matrices[0], to.matrices[0], 0.5f, half);
    const DrawMotion expected = perspective_draw(20, 2, 1, -15);
    for (int i = 0; i < 12; ++i) EXPECT_NEAR(half[i], expected.matrices[0][i], 1e-5f) << i;

    // The ends are exact.
    float end[12];
    interpolate_matrix(from.matrices[0], to.matrices[0], 1.0f, end);
    for (int i = 0; i < 12; ++i) EXPECT_EQ(end[i], to.matrices[0][i]);
}

TEST(GxInterpolator, ScaleIsInterpolatedApartFromRotation) {
    DrawMotion from = perspective_draw(0, 0, 0, -10), to = perspective_draw(90, 0, 0, -10);
    for (int row = 0; row < 3; ++row) {
        for (int c = 0; c < 3; ++c) to.matrices[0][4 * row + c] *= 3.0f;  // uniform scale 3
    }
    float half[12];
    interpolate_matrix(from.matrices[0], to.matrices[0], 0.5f, half);
    // 45 degrees at scale 2: no shrinking through the middle as an element-wise blend would.
    const float c = 2.0f * std::cos(kPi / 4), s = 2.0f * std::sin(kPi / 4);
    EXPECT_NEAR(half[0], c, 1e-5f);
    EXPECT_NEAR(half[2], s, 1e-5f);
    EXPECT_NEAR(half[5], 2.0f, 1e-5f);
    EXPECT_NEAR(half[8], -s, 1e-5f);
}

TEST(GxInterpolator, CorrectionsMoveVerticesToTheHalfwayPose) {
    const DrawMotion prev = perspective_draw(0, -2, 0, -10), curr = perspective_draw(30, 2, 1, -12);
    const std::vector<DrawMotion> a{prev}, b{curr};
    const std::vector<int32_t> matches = match_draws(a, b);
    ASSERT_EQ(matches, std::vector<int32_t>{0});
    MotionPlan plan;
    plan_motion(a, b, matches, 0.5f, plan);
    ASSERT_EQ(plan.interpolated, 1u);
    ASSERT_GE(plan.first[0], 0);

    DrawMotion half = curr;
    interpolate_matrix(prev.matrices[0], curr.matrices[0], 0.5f, half.matrices[0]);
    for (const auto& p : {std::array<float, 3>{1, 1, 0}, {-1, 0.5f, 1}, {0.25f, -1, -1}}) {
        const auto moved = corrected(plan.corrections[plan.first[0]], transform(curr, p.data()));
        const auto expected = transform(half, p.data());
        for (int i = 0; i < 4; ++i) EXPECT_NEAR(moved[i], expected[i], 1e-3f * std::fabs(expected[3])) << i;
    }

    // At alpha 1 nothing moves.
    plan_motion(a, b, matches, 1.0f, plan);
    EXPECT_EQ(plan.interpolated, 0u);
    EXPECT_EQ(plan.first[0], -1);
}

TEST(GxInterpolator, DistantGeometryKeepsItsDepthWhileTheCameraMovesAlongTheView) {
    // A race camera (near 1.3, far 500000) moving 62 units a frame along its view, and a
    // backdrop 130000 units away: its depth is within a millionth of the far plane, closer
    // than the single-precision rounding of a correction that recovers the constant from z.
    auto backdrop = [](float tz) {
        DrawMotion d = perspective_draw(0, 10881.5f, 4480, tz);
        const float p[6] = {1.05285f, 0, 1.92098f, 0, -2.60001e-06f, -1.3f};
        const float v[6] = {304, -228, 1.40929e+07f, 646, 570, 1.67772e+07f};
        std::copy(p, p + 6, d.projection);
        std::copy(v, v + 6, d.viewport);
        const float bounds[6] = {-25000, -25000, 0, 25000, 25000, 0};
        std::copy(bounds, bounds + 6, d.bounds);
        return d;
    };
    const DrawMotion prev = backdrop(-133810), curr = backdrop(-133872);
    const std::vector<DrawMotion> a{prev}, b{curr};
    for (const float alpha : {0.0f, 0.25f, 0.5f, 0.75f}) {
        MotionPlan plan;
        plan_motion(a, b, match_draws(a, b), alpha, plan);
        ASSERT_GE(plan.first[0], 0) << alpha;
        DrawMotion pose = curr;
        interpolate_matrix(prev.matrices[0], curr.matrices[0], alpha, pose.matrices[0]);
        for (const auto& p : {std::array<float, 3>{-25000, -25000, 0}, {25000, 3000, 0}, {0, 25000, 0}}) {
            const auto moved = corrected(plan.corrections[plan.first[0]], transform(curr, p.data()));
            const auto want = transform(pose, p.data());
            ASSERT_GT(want[3], 0.0f);
            EXPECT_NEAR(moved[2] / moved[3], want[2] / want[3], 5e-7) << alpha;  // a few float steps
            EXPECT_NEAR(moved[0] / moved[3], want[0] / want[3], 1e-5) << alpha;
            EXPECT_NEAR(moved[1] / moved[3], want[1] / want[3], 1e-5) << alpha;
        }
    }
}

TEST(GxInterpolator, TeleportsAndCutsSnapToTheNewestFrame) {
    // One draw jumping across the scene is drawn as recorded.
    const std::vector<DrawMotion> a{perspective_draw(0, 0, 0, -10)}, b{perspective_draw(0, 500, 0, -10)};
    MotionPlan plan;
    plan_motion(a, b, match_draws(a, b), 0.5f, plan);
    EXPECT_EQ(plan.first[0], -1);
    EXPECT_FALSE(plan.cut);

    // Most of the scene jumping is a camera cut: nothing is interpolated, not even the rest.
    std::vector<DrawMotion> prev, curr;
    for (int i = 0; i < 4; ++i) {
        prev.push_back(perspective_draw(0, 0, 0, -10));
        curr.push_back(perspective_draw(0, i < 3 ? 300.0f : 0.5f, 0, -10));
        prev.back().key = curr.back().key = 100 + i;  // four different objects
    }
    plan_motion(prev, curr, match_draws(prev, curr), 0.5f, plan);
    EXPECT_TRUE(plan.cut);
    EXPECT_EQ(plan.interpolated, 0u);

    // A field of view that snaps between the frames is a cut too.
    DrawMotion zoomed = perspective_draw(0, 0.5f, 0, -10);
    zoomed.projection[0] *= 2.0f;
    const std::vector<DrawMotion> c{zoomed};
    plan_motion(a, c, match_draws(a, c), 0.5f, plan);
    EXPECT_EQ(plan.first[0], -1);
}

TEST(GxInterpolator, OrthographicDrawsStayAsRecorded) {
    const std::vector<DrawMotion> a{orthographic_draw()}, b{orthographic_draw()};
    const std::vector<int32_t> matches = match_draws(a, b);
    EXPECT_EQ(matches[0], -1);
    MotionPlan plan;
    plan_motion(a, b, matches, 0.5f, plan);
    EXPECT_EQ(plan.first[0], -1);
    EXPECT_EQ(plan.interpolated, 0u);
}

TEST(GxInterpolator, MismatchedDrawsFallBackOrBorrowASharedMatrix) {
    const DrawMotion prev = perspective_draw(0, 0, 0, -10), curr = perspective_draw(0, 1, 0, -10);
    DrawMotion other_key = curr, other_shape = curr;
    other_key.key = 43;
    for (float& b : other_shape.bounds) b *= 4.0f;  // same key, different geometry

    // Unpaired draws alone stay as recorded.
    std::vector<DrawMotion> a{prev}, b{other_shape};
    std::vector<int32_t> matches = match_draws(a, b);
    EXPECT_EQ(matches[0], -1);
    MotionPlan plan;
    plan_motion(a, b, matches, 0.5f, plan);
    EXPECT_EQ(plan.first[0], -1);

    // Next to a paired draw with the same matrix, they move with it.
    b = {curr, other_key};
    DrawMotion unrelated = perspective_draw(10, 3, 0, -10);
    unrelated.key = 44;
    b.push_back(unrelated);
    matches = match_draws(a, b);
    EXPECT_EQ(matches, (std::vector<int32_t>{0, -1, -1}));
    plan_motion(a, b, matches, 0.5f, plan);
    ASSERT_GE(plan.first[0], 0);
    ASSERT_GE(plan.first[1], 0);
    EXPECT_EQ(plan.first[2], -1);
    EXPECT_EQ(plan.first[0], plan.first[1]);  // one shared block
}

TEST(GxInterpolator, MirroredMatricesBlendAndMirrorFlipsSnap) {
    // Mirrored in both frames: the reflection stays, the rotation turns.
    DrawMotion from = perspective_draw(0, 0, 0, -10), to = perspective_draw(40, 4, 2, -20);
    scale_axes(from, -1, 1, 1);
    scale_axes(to, -1, 1, 1);
    float half[12];
    interpolate_matrix(from.matrices[0], to.matrices[0], 0.5f, half);
    DrawMotion expected = perspective_draw(20, 2, 1, -15);
    scale_axes(expected, -1, 1, 1);
    for (int i = 0; i < 12; ++i) EXPECT_NEAR(half[i], expected.matrices[0][i], 1e-5f) << i;

    // Mirrored in one frame only: no flattening through the middle, the newer frame as is.
    const DrawMotion plain = perspective_draw(0, 1, 0, -10);
    DrawMotion flipped = perspective_draw(0, 1.5f, 0, -10);
    scale_axes(flipped, -1, 1, 1);
    interpolate_matrix(plain.matrices[0], flipped.matrices[0], 0.5f, half);
    for (int i = 0; i < 12; ++i) EXPECT_EQ(half[i], flipped.matrices[0][i]) << i;

    const std::vector<DrawMotion> a{plain}, b{flipped};
    MotionPlan plan;
    plan_motion(a, b, match_draws(a, b), 0.5f, plan);
    expect_moved_to(plan, 0, flipped, flipped);
}

TEST(GxInterpolator, RotationsNearAHalfTurnTakeTheShortWay) {
    const DrawMotion from = perspective_draw(0, 0, 0, -10), to = perspective_draw(178, 0, 0, -10);
    float half[12];
    interpolate_matrix(from.matrices[0], to.matrices[0], 0.5f, half);
    const DrawMotion expected = perspective_draw(89, 0, 0, -10);
    for (int i = 0; i < 12; ++i) EXPECT_NEAR(half[i], expected.matrices[0][i], 1e-4f) << i;

    interpolate_matrix(to.matrices[0], from.matrices[0], 0.25f, half);
    const DrawMotion back = perspective_draw(133.5f, 0, 0, -10);
    for (int i = 0; i < 12; ++i) EXPECT_NEAR(half[i], back.matrices[0][i], 1e-4f) << i;
}

TEST(GxInterpolator, FastSpinsKeepTheNewerRotationAndStillMove) {
    // 90 degrees in one frame is too fast to slerp; translation and scale still blend.
    DrawMotion prev = perspective_draw(0, -2, 0, -10), curr = perspective_draw(90, 2, 0, -10);
    scale_axes(curr, 2, 2, 2);
    const std::vector<DrawMotion> a{prev}, b{curr};
    MotionPlan plan;
    plan_motion(a, b, match_draws(a, b), 0.5f, plan);
    ASSERT_EQ(plan.interpolated, 1u);
    DrawMotion expected = perspective_draw(90, 0, 0, -10);
    scale_axes(expected, 1.5f, 1.5f, 1.5f);
    expect_moved_to(plan, 0, curr, expected);
}

TEST(GxInterpolator, ShearedAndSingularMatricesBlendElementWise) {
    DrawMotion from = perspective_draw(0, 0, 0, -10), to = perspective_draw(30, 2, 0, -10);
    to.matrices[0][1] += 0.5f;  // shear x by y
    DrawMotion flat = perspective_draw(10, 1, 0, -10);
    for (int row = 0; row < 3; ++row) flat.matrices[0][4 * row + 1] = 0;  // no y axis
    for (const DrawMotion* other : {&to, &flat}) {
        float half[12];
        interpolate_matrix(from.matrices[0], other->matrices[0], 0.5f, half);
        for (int i = 0; i < 12; ++i) {
            EXPECT_NEAR(half[i], 0.5f * (from.matrices[0][i] + other->matrices[0][i]), 1e-6f) << i;
        }
    }
}

TEST(GxInterpolator, MultiMatrixDrawsMoveEverySlotOnItsOwn) {
    DrawMotion prev = perspective_draw(0, -1, 0, -10), curr = perspective_draw(20, 1, 0, -10);
    prev.slots = curr.slots = 2;
    const DrawMotion prev_arm = perspective_draw(10, 0, 1, -12), curr_arm = perspective_draw(-10, 0, 2, -12);
    std::copy(prev_arm.matrices[0], prev_arm.matrices[0] + 12, prev.matrices[1]);
    std::copy(curr_arm.matrices[0], curr_arm.matrices[0] + 12, curr.matrices[1]);
    const std::vector<DrawMotion> a{prev}, b{curr};
    MotionPlan plan;
    plan_motion(a, b, match_draws(a, b), 0.5f, plan);
    ASSERT_EQ(plan.interpolated, 1u);

    DrawMotion expected = curr;
    for (uint32_t slot = 0; slot < 2; ++slot) {
        interpolate_matrix(prev.matrices[slot], curr.matrices[slot], 0.5f, expected.matrices[slot]);
    }
    expect_moved_to(plan, 0, curr, expected, 0);
    expect_moved_to(plan, 0, curr, expected, 1);
    // Unused slots repeat the first, so a stray matrix index cannot read garbage.
    for (uint32_t slot = 2; slot < kMotionSlots; ++slot) {
        EXPECT_EQ(plan.corrections[plan.first[0] + slot], plan.corrections[plan.first[0]]) << slot;
    }
}

TEST(GxInterpolator, MalformedSlotsAndMatchesAreDrawnAsRecorded) {
    const DrawMotion prev = perspective_draw(0, 0, 0, -10), curr = perspective_draw(0, 1, 0, -10);
    DrawMotion too_many = curr, two_slots = curr;
    too_many.slots = kMotionSlots + 1;
    two_slots.slots = 2;
    const std::vector<DrawMotion> a{prev};

    // match_draws pairs neither: too many slots, or a different number of them.
    for (const DrawMotion& draw : {too_many, two_slots}) {
        const std::vector<DrawMotion> b{draw};
        EXPECT_EQ(match_draws(a, b), std::vector<int32_t>{-1});
    }
    // plan_motion takes any matches: out of range, too many slots or fewer older matrices.
    MotionPlan plan;
    const std::vector<DrawMotion> b{curr, too_many, two_slots};
    plan_motion(a, b, std::vector<int32_t>{5, 0, 0}, 0.5f, plan);
    EXPECT_EQ(plan.first, (std::vector<int32_t>{-1, -1, -1}));
    EXPECT_EQ(plan.interpolated, 0u);
    EXPECT_FALSE(plan.cut);
}

TEST(GxInterpolator, ProjectionShiftsAndDepthChangesAreCuts) {
    const DrawMotion prev = perspective_draw(0, 0, 0, -10);
    const std::vector<DrawMotion> a{prev};
    auto planned = [&](int term, float value) {
        DrawMotion curr = perspective_draw(0, 0.5f, 0, -10);
        curr.projection[term] = value;
        const std::vector<DrawMotion> b{curr};
        MotionPlan plan;
        plan_motion(a, b, match_draws(a, b), 0.5f, plan);
        return plan.first[0] >= 0;
    };
    EXPECT_TRUE(planned(1, 0.05f));  // a small off-center drift still moves
    EXPECT_FALSE(planned(1, 0.5f));  // off-center shifts
    EXPECT_FALSE(planned(3, -0.5f));
    EXPECT_FALSE(planned(4, prev.projection[4] * 2));  // depth range
    EXPECT_FALSE(planned(5, prev.projection[5] * 0.5f));
}

// Identical objects drawn several times (item boxes: one model, one key) pair with the
// copy nearest to where they were, after the camera's own motion, never by draw order.
TEST(GxInterpolator, RepeatedObjectsPairByPositionNotByDrawOrder) {
    // The track (a key of its own) gives the camera motion; boxes stand 6 units apart.
    const auto scene = boxes_scene;
    const std::vector<DrawMotion> prev = scene(0, {-6, 0, 6});

    // Drawn in another order.
    EXPECT_EQ(match_draws(prev, scene(0, {6, -6, 0})), (std::vector<int32_t>{0, 3, 1, 2}));
    // The camera moves 4 units: the box first in line was culled, and the next one must
    // not take its place although it is now nearer where that one was drawn.
    EXPECT_EQ(match_draws(prev, scene(4, {0, 6})), (std::vector<int32_t>{0, 2, 3}));
    // A box coming into view has no counterpart.
    EXPECT_EQ(match_draws(scene(0, {0, 6}), scene(0, {-6, 0, 6})), (std::vector<int32_t>{0, -1, 1, 2}));

    // Parts that move together (the wheels of a kart, close to each other) keep their order.
    // The track (two pieces, so the camera is theirs) stands still; the kart's body moves
    // with its wheels.
    std::vector<DrawMotion> wheels_prev, wheels_curr;
    for (const uint64_t key : {1, 3}) {
        wheels_prev.push_back(perspective_draw(0, 0, 0, -20));
        wheels_prev.back().key = key;
        wheels_curr.push_back(wheels_prev.back());
    }
    wheels_prev.push_back(perspective_draw(0, 0, 0, -20));
    wheels_curr.push_back(perspective_draw(30, 1.5f, 0, -20));
    wheels_prev.back().key = wheels_curr.back().key = 2;
    for (const float x : {-1.0f, 1.0f, -1.0f, 1.0f}) {
        wheels_prev.push_back(perspective_draw(0, x, 0, -20));
        wheels_curr.push_back(perspective_draw(30, x + 1.5f, 0, -20));
    }
    EXPECT_EQ(match_draws(wheels_prev, wheels_curr), (std::vector<int32_t>{0, 1, 2, 3, 4, 5, 6}));
}

// One row of boxes culled and another revealed further on, as many and moving alike in
// draw order, are different boxes: nothing else moved with them, so none pair up.
TEST(GxInterpolator, DisjointRowsOfObjectsStayUnpaired) {
    // Two objects of another key, far away, that moved just as far.
    auto with_movers = [](std::vector<DrawMotion> draws, float camera_x, float moved) {
        for (const float x : {40.0f, 60.0f}) {
            draws.push_back(perspective_draw(0, camera_x + x + moved, 0, -20));
            draws.back().key = 5;
        }
        return draws;
    };
    for (const float camera_x : {0.0f, 4.0f}) {
        const std::vector<DrawMotion> prev = boxes_scene(0, {-3, 0}), curr = boxes_scene(camera_x, {3, 6});
        EXPECT_EQ(match_draws(prev, curr), (std::vector<int32_t>{0, -1, -1})) << camera_x;
        EXPECT_EQ(match_draws(with_movers(prev, 0, 0), with_movers(curr, camera_x, 6)),
                  (std::vector<int32_t>{0, -1, -1, 3, 4}))
            << camera_x;
    }
}

// A row of boxes as often in both frames, the first culled and a new one entering at the
// end: every box moving by the spacing is the same row in draw order, but the boxes stand
// where they were, so the new one is unpaired and none blends into its neighbor.
TEST(GxInterpolator, ShiftedRowsOfStillObjectsPairInPlace) {
    const std::vector<DrawMotion> prev = boxes_scene(0, {-6, 0, 6});
    EXPECT_EQ(match_draws(prev, boxes_scene(0, {0, 6, 12})), (std::vector<int32_t>{0, 2, 3, -1}));
    EXPECT_EQ(match_draws(prev, boxes_scene(4, {0, 6, 12})), (std::vector<int32_t>{0, 2, 3, -1}));  // camera moved
}

// Several karts of one model: their wheels share a key, and each kart moves at its own
// speed, some further in a frame than half the spacing of their wheels (where a wheel ends
// up nearer another's old place than its own).
TEST(GxInterpolator, WheelsOfKartsAtDifferentSpeedsAllPair) {
    // Wheels 3 apart along the kart's way (x) and 2 across (z); kart speeds per frame.
    const float speeds[] = {1.5f, 2.5f, 0.4f};
    std::vector<DrawMotion> prev{perspective_draw(0, 0, 0, -30)}, curr{prev[0]};
    prev[0].key = curr[0].key = 1;  // the track: the camera stands still
    for (size_t kart = 0; kart < std::size(speeds); ++kart) {
        const float x = -12.0f + 10.0f * kart;
        // The body, a key the karts share, moving with its wheels.
        prev.push_back(perspective_draw(0, x, 0, -30));
        curr.push_back(perspective_draw(30, x + speeds[kart], 0, -30));
        prev.back().key = curr.back().key = 2;
        for (const float wx : {1.5f, -1.5f}) {
            for (const float wz : {-1.0f, 1.0f}) {
                prev.push_back(perspective_draw(0, x + wx, 0, -30 + wz));
                curr.push_back(perspective_draw(30, x + wx + speeds[kart], 0, -30 + wz));  // turning
            }
        }
    }
    std::vector<int32_t> in_order(curr.size());
    for (size_t i = 0; i < in_order.size(); ++i) in_order[i] = static_cast<int32_t>(i);
    const std::vector<int32_t> matches = match_draws(prev, curr);
    EXPECT_EQ(matches, in_order);

    MotionPlan plan;
    plan_motion(prev, curr, matches, 0.5f, plan);
    EXPECT_EQ(plan.interpolated, curr.size());
    for (size_t i = 1; i < curr.size(); ++i) {
        DrawMotion halfway = curr[i];
        interpolate_matrix(prev[i].matrices[0], curr[i].matrices[0], 0.5f, halfway.matrices[0]);
        expect_moved_to(plan, i, curr[i], halfway);
    }
}

// NaN and infinite matrix entries (a std::max would drop a NaN) pair with nothing that
// moves, give no camera motion and never make a correction.
TEST(GxInterpolator, NonFiniteMatricesNeitherPairNorMove) {
    const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    std::vector<DrawMotion> prev = boxes_scene(0, {-6, 0, 6}), curr = boxes_scene(0, {-6, 0, 6});
    prev[0].matrices[0][1] = nan;  // the camera
    curr[2].matrices[0][3] = nan;
    curr[3].matrices[0][0] = inf;
    const std::vector<int32_t> matches = match_draws(prev, curr);
    EXPECT_EQ(matches, (std::vector<int32_t>{0, 1, -1, -1}));

    MotionPlan plan;
    plan_motion(prev, curr, matches, 0.5f, plan);
    EXPECT_EQ(plan.first[0], -1);  // its older matrix is not finite
    EXPECT_GE(plan.first[1], 0);
    EXPECT_EQ(plan.first[2], -1);
    EXPECT_EQ(plan.first[3], -1);
    for (const Mat4& correction : plan.corrections) {
        for (const float v : correction) EXPECT_TRUE(std::isfinite(v));
    }
}

// A plan prepared once and evaluated at several alphas, in any order, gives exactly
// the corrections of a plan made for each alpha on its own.
TEST(GxInterpolator, PreparedPlansEvaluateLikeSingleShotPlans) {
    std::vector<DrawMotion> prev, curr;
    for (int i = 0; i < 4; ++i) {
        prev.push_back(perspective_draw(10.0f * i, i, 0, -10));
        curr.push_back(perspective_draw(10.0f * i + 25, i + 0.5f, 0.25f * i, -11));
        prev.back().key = curr.back().key = 200 + i;
    }
    scale_axes(curr[2], 1.5f, 1.0f, 0.75f);
    const std::vector<int32_t> matches = match_draws(prev, curr);
    MotionPlan prepared;
    prepare_motion(prev, curr, matches, prepared);
    ASSERT_GT(prepared.interpolated, 0u);
    for (const float alpha : {0.9f, 0.25f, 0.0f, 0.5f, 0.75f}) {
        evaluate_motion(prepared, alpha);
        for (size_t i = 0; i < curr.size(); ++i) {
            DrawMotion pose = curr[i];
            interpolate_matrix(prev[i].matrices[0], curr[i].matrices[0], alpha, pose.matrices[0]);
            expect_moved_to(prepared, i, curr[i], pose);
        }
        MotionPlan single;
        plan_motion(prev, curr, matches, alpha, single);
        EXPECT_EQ(prepared.first, single.first);
        ASSERT_EQ(prepared.corrections.size(), single.corrections.size());
        for (size_t k = 0; k < single.corrections.size(); ++k) {
            for (int e = 0; e < 16; ++e) {
                EXPECT_EQ(prepared.corrections[k][e], single.corrections[k][e]) << "alpha " << alpha;
            }
        }
    }
}
