#include <algorithm>
#include <atomic>
#include <cstdio>
#include <map>
#include <string>

#include "redshell/hle.h"
#include "redshell/hooks.h"

namespace redshell {
namespace {

struct Slot {
    const HleImport* import = nullptr;
    hle::Handler handler = nullptr;
    uint64_t calls = 0;
};

std::map<std::string, hle::Handler>& handlers() {
    static std::map<std::string, hle::Handler> registered;
    return registered;
}

std::vector<Slot> g_slots;
void (*g_epilogue)(PpcContext&, Memory&) = nullptr;
bool g_trace = false;
// Single writer (the guest); relaxed loads let the watchdog thread read it.
std::atomic<uint64_t> g_total_calls{0};

}  // namespace

void hle_call(uint32_t slot, PpcContext& ctx, Memory& mem) {
    if (slot >= g_slots.size() || g_slots[slot].handler == nullptr) {
        const char* name = slot < g_slots.size() ? g_slots[slot].import->name : "?";
        const uint32_t address = slot < g_slots.size() ? g_slots[slot].import->address : 0;
        char message[160];
        std::snprintf(message, sizeof(message), "HLE function %s (%08X) has no runtime handler (called from LR=%08X)",
                      name, address, ctx.lr);
        report_fault(message, address);
        throw GuestFault(message, address);
    }
    Slot& entry = g_slots[slot];
    ++entry.calls;
    g_total_calls.store(g_total_calls.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    if (g_trace) {
        std::fprintf(stderr, "[hle] %s(%08X, %08X, %08X, %08X) lr=%08X\n", entry.import->name, ctx.r[3], ctx.r[4],
                     ctx.r[5], ctx.r[6], ctx.lr);
    }
    entry.handler(ctx, mem);
    if (g_trace) std::fprintf(stderr, "[hle]   %s -> %08X\n", entry.import->name, ctx.r[3]);
    if (g_epilogue) g_epilogue(ctx, mem);
}

namespace hle {

void register_handlers(std::span<const HandlerEntry> entries) {
    for (const HandlerEntry& entry : entries) handlers()[entry.name] = entry.handler;
}

BindReport bind(std::span<const HleImport> imports) {
    BindReport report;
    g_slots.assign(imports.size(), Slot{});
    g_total_calls.store(0, std::memory_order_relaxed);
    std::map<std::string, bool> used;
    for (size_t i = 0; i < imports.size(); ++i) {
        g_slots[i].import = &imports[i];
        const auto it = handlers().find(imports[i].name);
        if (it == handlers().end()) {
            report.missing.emplace_back(imports[i].name);
            continue;
        }
        g_slots[i].handler = it->second;
        used[it->first] = true;
        ++report.bound;
    }
    for (const auto& [name, handler] : handlers()) {
        if (!used.contains(name)) report.unused.push_back(name);
    }
    return report;
}

GuestFunction original(const char* name) {
    for (const Slot& slot : g_slots) {
        if (std::string_view(slot.import->name) == name) return slot.import->original;
    }
    return nullptr;
}

void set_epilogue(void (*epilogue)(PpcContext&, Memory&)) { g_epilogue = epilogue; }

void set_trace(bool enabled) { g_trace = enabled; }

std::vector<CallCount> call_counts() {
    std::vector<CallCount> counts;
    for (const Slot& slot : g_slots) {
        if (slot.calls != 0) counts.push_back({slot.import->name, slot.calls});
    }
    std::sort(counts.begin(), counts.end(), [](const CallCount& a, const CallCount& b) { return a.calls > b.calls; });
    return counts;
}

uint64_t total_calls() { return g_total_calls.load(std::memory_order_relaxed); }

}  // namespace hle
}  // namespace redshell
