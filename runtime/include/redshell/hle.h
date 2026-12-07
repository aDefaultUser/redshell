#pragma once

// Registry of HLE handlers. Runtime modules register handlers by guest symbol
// name; `bind` connects them to the HLE imports of a lifted image, whose
// trampolines then reach them through `hle_call`.

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "redshell/context.h"
#include "redshell/guest.h"

namespace redshell::hle {

using Handler = void (*)(PpcContext&, Memory&);

struct HandlerEntry {
    const char* name;
    Handler handler;
};

// Adds handlers; a later registration of the same name replaces the earlier one.
void register_handlers(std::span<const HandlerEntry> handlers);

struct BindReport {
    size_t bound = 0;
    std::vector<std::string> missing;  // imports without a registered handler
    std::vector<std::string> unused;   // registered handlers the image does not import
};

// Binds every import to its handler. Imports without one fault when called.
BindReport bind(std::span<const HleImport> imports);

// Lifted body of an import, or nullptr when the image does not import `name`.
GuestFunction original(const char* name);

// Called after every handler, from the thread that made the HLE call.
void set_epilogue(void (*epilogue)(PpcContext&, Memory&));
// Prints each HLE call as it happens.
void set_trace(bool enabled);

struct CallCount {
    const char* name;
    uint64_t calls;
};
// Imports that were called at least once, most called first.
std::vector<CallCount> call_counts();
uint64_t total_calls();

}  // namespace redshell::hle
