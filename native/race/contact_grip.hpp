#pragma once

namespace native::course {

// 0x8057C3D4 when the body record's floor came from bottomed wheels (0x805B78D0): the body's
// handling (KartCollide +0x68) joins the wheels' handling sum as one more contact. 0x805B6724
// resets it to 0 and writes 1 only when no body sphere touched anything, and a body query that
// 0x80596CFC skipped leaves the 0.
inline float bottomedHandling(float wheelHandling, unsigned wheels, bool bodyTouchedOrSkipped) {
    return (wheelHandling + (bodyTouchedOrSkipped ? 0.f : 1.f)) / float(wheels + 1);
}

}  // namespace native::course
