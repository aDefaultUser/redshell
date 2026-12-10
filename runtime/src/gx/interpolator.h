#pragma once

// Motion interpolation between two rendered GX frames, for presenting more frames than
// the game simulates. Every perspective draw of the newer frame is paired with its
// counterpart in the older one; the position matrices of a pair are blended (rotation
// by quaternion slerp, scale and translation linearly) and turned into a clip-space
// correction that the vertex shader applies to the newer frame's vertices. Orthographic
// draws (2D layouts, HUD, full-screen passes), unpaired draws and anything that jumps
// too far between the frames (camera cuts, teleports) are drawn as recorded.

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace redshell::gx {

// Position matrices one draw can interpolate (distinct matrix indices of its vertices).
inline constexpr uint32_t kMotionSlots = 10;

// What the interpolator knows about one draw.
struct DrawMotion {
    uint64_t key = 0;          // primitive, vertex count, pipeline, textures, matrix indices
    bool perspective = false;  // orthographic draws are never interpolated
    uint32_t slots = 0;        // matrices in use; 0: the draw cannot be interpolated
    float matrices[kMotionSlots][12] = {};  // 3x4 row-major model-view matrices, by slot
    float projection[6] = {};               // the XF projection parameters
    float viewport[6] = {};                 // the XF viewport scale and offset (x, y, z)
    float bounds[6] = {};                   // object-space bounding box: min xyz, max xyz
};

// A column-major 4x4 matrix (GLSL mat4). Corrections act on (x, y, 1, w) of a clip-space
// position: a perspective draw's clip z is an affine function of its w, so the constant
// takes its place and the correction writes a new z.
using Mat4 = std::array<float, 16>;

// Blends two 3x4 matrices at `alpha` (0: `from`, 1: `to`): rotation by slerp, scale and
// translation linearly, or element-wise when either matrix has shear or no inverse. A
// matrix mirrored in one frame only is not blended: the result is `to`.
void interpolate_matrix(const float from[12], const float to[12], float alpha, float out[12]);

// For every draw of `curr`, the index of its counterpart in `prev`, or -1. Draws pair up
// by key and only with matching object bounds. A key drawn more than once (item boxes,
// wheels) pairs by nearest position, with the camera's motion taken out: culling and
// depth sorting shift the order of identical objects, and pairing neighbors would blend
// between them. When it is drawn as often in both frames and no draw stands where
// another one was, runs of draws that order pairs alike (the wheels of each kart, which
// can travel further than their spacing) pair by order of occurrence instead, provided a
// paired draw of another key moves alike beside them (the kart's body).
std::vector<int32_t> match_draws(std::span<const DrawMotion> prev, std::span<const DrawMotion> curr);

// A 3x4 matrix split into rotation (quaternion x, y, z, w), per-axis scale and translation.
struct Pose {
    double rotation[4];
    double scale[3];
    double translation[3];
};

// One matrix slot's motion between the two frames, decomposed once for every alpha.
struct SlotMotion {
    enum class Blend : uint8_t {
        Pose,      // rotation by slerp, scale and translation linearly
        Slide,     // spinning too fast to slerp: the newer rotation, scale and translation linearly
        Elements,  // sheared or singular: element-wise
        Newest,    // mirrored in one frame only: the newer matrix
    };
    Blend blend = Blend::Newest;
    float from[12], to[12];  // the older and newer matrix
    Pose from_pose, to_pose;
    float from_projection[6], to_projection[6];
    float viewport[6];
    double inverse[16];  // row-major: the newer clip transform with constant depth, inverted
    Mat4 newest;         // the correction at alpha 1: where a non-finite one falls back to
};

struct MotionPlan {
    // Per draw of `curr`: the first of its kMotionSlots corrections in `corrections`, or -1
    // to draw it as recorded. Draws moving alike share the same block.
    std::vector<int32_t> first;
    std::vector<Mat4> corrections;      // by evaluate_motion(), for one alpha
    std::vector<SlotMotion> motions;    // by prepare_motion(), one per correction
    std::vector<uint32_t> slots;        // by prepare_motion(), per block: slots in use (the rest repeat the first)
    uint32_t interpolated = 0;  // draws with corrections
    bool cut = false;           // most paired draws jumped: the whole frame is drawn as recorded
};

// Everything about moving each draw of `curr` from its pose in `prev` that does not depend
// on how far: which draws move, sharing which blocks, and each slot's decomposed motion.
// `matches` comes from match_draws(prev, curr). Draws without a counterpart borrow the
// motion of a paired draw that used the same matrix (a camera shared by the whole scene,
// say). `prev` and `curr` need not outlive the plan.
void prepare_motion(std::span<const DrawMotion> prev, std::span<const DrawMotion> curr,
                    std::span<const int32_t> matches, MotionPlan& plan);

// Fills plan.corrections with the corrections that move each planned draw to its pose at
// `alpha` between `prev` (0) and `curr` (1).
void evaluate_motion(MotionPlan& plan, float alpha);

// prepare_motion() and evaluate_motion() in one; at `alpha` 1 or more nothing moves.
void plan_motion(std::span<const DrawMotion> prev, std::span<const DrawMotion> curr,
                 std::span<const int32_t> matches, float alpha, MotionPlan& plan);

}  // namespace redshell::gx
