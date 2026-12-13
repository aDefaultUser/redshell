#pragma once

#include "course_physics.hpp"

namespace native::race {
struct CourseRoute;
}

namespace native::course {

struct CourseAssets;

// The objects present in a one-player race (presence bit 0) that add collision or a surface
// velocity, with their collision files matched without case. The spans point into assets.
CourseObjects loadCourseObjects(const CourseAssets&, const race::CourseRoute&);

}  // namespace native::course
