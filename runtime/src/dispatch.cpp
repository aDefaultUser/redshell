#include "redshell/dispatch.h"

#include <algorithm>
#include <cstdio>

#include "redshell/hooks.h"

namespace redshell {
namespace {
std::span<const FunctionEntry> g_table;
DispatchFallback g_fallback = nullptr;
}  // namespace

void set_function_table(std::span<const FunctionEntry> entries) { g_table = entries; }

std::span<const FunctionEntry> function_table() { return g_table; }

GuestFunction find_function(uint32_t address) noexcept {
    const auto it = std::lower_bound(g_table.begin(), g_table.end(), address,
                                     [](const FunctionEntry& entry, uint32_t value) { return entry.address < value; });
    return it != g_table.end() && it->address == address ? it->function : nullptr;
}

void set_dispatch_fallback(DispatchFallback fallback) { g_fallback = fallback; }

void dispatch_miss(PpcContext& ctx, Memory& mem, uint32_t address) {
    if (g_fallback != nullptr && g_fallback(ctx, mem, address)) return;
    lookup(address)(ctx, mem);
}

GuestFunction lookup(uint32_t address) {
    if (const GuestFunction function = find_function(address)) return function;
    char message[96];
    std::snprintf(message, sizeof(message), "indirect branch to %08X: no lifted function starts there", address);
    report_fault(message, address);
    throw GuestFault(message, address);
}

}  // namespace redshell
