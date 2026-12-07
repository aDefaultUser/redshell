#pragma once

// Everything lifted guest code needs. Generated code lives in redshell::guest
// and calls these helpers unqualified.

#include <cmath>
#include <cstdint>

#include "redshell/context.h"
#include "redshell/dispatch.h"
#include "redshell/fpu.h"
#include "redshell/guest.h"
#include "redshell/hooks.h"
#include "redshell/memory.h"
#include "redshell/ops.h"

// Guest tail calls and indirect jumps must not grow the host stack, so a
// compiler without guaranteed tail calls cannot build lifted code.
#if defined(__clang__)
#define REDSHELL_MUSTTAIL [[clang::musttail]]
#elif defined(__has_cpp_attribute) && __has_cpp_attribute(gnu::musttail)
#define REDSHELL_MUSTTAIL [[gnu::musttail]]
#else
#error "RedShell needs a compiler with guaranteed tail calls ([[clang::musttail]] or [[gnu::musttail]])"
#endif
