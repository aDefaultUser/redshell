#pragma once

// Address -> lifted function lookup for indirect branches (bctr, bctrl, blrl).

#include <cstdint>
#include <span>

#include "redshell/context.h"

namespace redshell {

class Memory;

using GuestFunction = void (*)(PpcContext&, Memory&);

struct FunctionEntry {
    uint32_t address;
    GuestFunction function;
};

// Installs the table of lifted functions; entries must be sorted by address.
void set_function_table(std::span<const FunctionEntry> entries);
std::span<const FunctionEntry> function_table();

// Returns nullptr when no lifted function starts at `address`.
GuestFunction find_function(uint32_t address) noexcept;
// Like find_function, but raises a GuestFault for unknown targets.
GuestFunction lookup(uint32_t address);

// Runs instead of the fault when `dispatch` (an indirect call) finds no lifted function at
// `address`; returns false to fault after all. Lookups that succeed never reach it.
using DispatchFallback = bool (*)(PpcContext& ctx, Memory& mem, uint32_t address);
void set_dispatch_fallback(DispatchFallback fallback);
void dispatch_miss(PpcContext& ctx, Memory& mem, uint32_t address);

inline void dispatch(PpcContext& ctx, Memory& mem, uint32_t address) {
    if (const GuestFunction function = find_function(address)) [[likely]] {
        function(ctx, mem);
        return;
    }
    dispatch_miss(ctx, mem, address);
}

}  // namespace redshell
