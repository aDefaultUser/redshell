#pragma once

#include <memory>

#include "archive.hpp"

namespace native::course {

struct View;

// The course's depth blur and glow from posteffect/posteffect.bdof and
// posteffect/posteffect.bblm. Both derive from the rendered 608x456 world:
// a half-size copy of the image feeds the glow and the blur, the blur is
// blended in first and the glow last, before mirroring and the HUD.
class CourseEffects {
public:
    // Without `glow` only the depth blur runs.
    CourseEffects(const Archive& members, bool glow);
    ~CourseEffects();
    CourseEffects(const CourseEffects&) = delete;
    CourseEffects& operator=(const CourseEffects&) = delete;

    // Requires a current OpenGL 4.5 context, here and for apply.
    void init();
    // `target` holds the scene's `color` texture and its `depth` texture.
    // Restores the GL state the passes change.
    void apply(unsigned target, unsigned color, unsigned depth, const View& view);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

}  // namespace native::course
