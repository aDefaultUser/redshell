#pragma once

// Crash and hang diagnostics for lifted code. Lifted functions are host functions
// named fn_XXXXXXXX (exported with -rdynamic), so a host backtrace is a guest call
// stack: it is printed with guest symbol names on memory faults and guest faults
// (bad branch targets, missing HLE handlers). A watchdog thread reports hangs with the
// registers of the guest thread that stopped making progress.

#include <cstdint>
#include <cstdio>

#include "redshell/memory.h"

namespace redshell::hle {

class Kernel;

// Installs fatal-signal handlers (on an alternate stack) and the GuestFault reporter.
void install_diagnostics(const Memory& mem);
// Exits with a diagnostic when the kernel sees no HLE call or time-base read for
// `seconds` (0 disables it). Runs on a host thread; stop it before the kernel goes away.
void start_watchdog(const Kernel& kernel, unsigned seconds);
void stop_watchdog();
// Prints the guest frames on the current host stack and the running thread's registers.
void print_guest_state(FILE* out);

}  // namespace redshell::hle
