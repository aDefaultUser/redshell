#pragma once

// The transform unit (XF) on the CPU: position/normal matrices, projection and
// viewport, the two lighting channels and texture coordinate generation (with
// post-transform "dual" matrices), producing Vulkan clip-space vertices for the
// EFB. Primitive assembly turns every GX primitive into a triangle list.

#include <cstdint>
#include <span>
#include <vector>

#include "gx/fifo.h"
#include "gx/regs.h"

namespace redshell::gx {

// The EFB in GX pixels; the Vulkan renderer may render it at a multiple of this size.
inline constexpr uint32_t kEfbWidth = 640;
inline constexpr uint32_t kEfbHeight = 528;

struct OutputVertex {
    float position[4];  // Vulkan clip space for a kEfbWidth x kEfbHeight target, depth in [0, 1]
    float color[2][4];
    float tex[8][3];  // s, t, q
    uint32_t matrix;  // the position matrix index (VkRenderer: the draw's motion slot)
};

// Transforms, lights and texture-maps every vertex of `call` (one output per input).
void transform_vertices(const Registers& regs, const DrawCall& call, std::vector<OutputVertex>& out);

// Appends the triangles of `primitive` over `vertices` to `out`. Lines and points
// become quads of the BP line width / point size. Returns false for primitives that
// are lines or points (they are never culled).
bool assemble_triangles(const Registers& regs, Primitive primitive, std::span<const OutputVertex> vertices,
                        std::vector<OutputVertex>& out);

struct Rect {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // [x0, x1) x [y0, y1)
    bool empty() const { return x1 <= x0 || y1 <= y0; }
};
// The viewport in EFB pixels, clamped to the EFB.
Rect viewport_rect(const Registers& regs);
// The BP scissor box (with its offset) in EFB pixels, clamped to the EFB.
Rect scissor_rect(const Registers& regs);

}  // namespace redshell::gx
