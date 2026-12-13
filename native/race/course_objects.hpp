#pragma once

#include "course_physics.hpp"

namespace native::race {
struct CourseRoute;
}

namespace native::course {

struct CourseAssets;

// The objects present in a one-player race (presence bit 0) that add collision or a surface
// velocity, with their collision files matched without case. The spans point into assets. Each
// keeps its route row for enable.cobj, and on Retro courses a single collision file is first
// looked up by its placement index (803D2360). Some objects time themselves by the race's class
// and course slot.
CourseObjects loadCourseObjects(const CourseAssets&, const race::CourseRoute&, bool retro = false,
                                RaceSettings race = {});

}  // namespace native::course
