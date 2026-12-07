#include "redshell/hooks.h"

#include <chrono>
#include <cstdio>

#include "redshell/memory.h"

namespace redshell {
namespace {

SystemHooks g_hooks;

constexpr uint32_t kSprTbl = 284;  // write-only time base lower
constexpr uint32_t kSprTbu = 285;  // write-only time base upper
constexpr uint32_t kTbrLower = 268;

std::string format_fault(const char* what, uint32_t a, uint32_t b) {
    char message[128];
    std::snprintf(message, sizeof(message), "%s (%08X, %08X)", what, a, b);
    return message;
}

uint64_t host_ticks() {
    static const auto start = std::chrono::steady_clock::now();
    const auto elapsed = std::chrono::steady_clock::now() - start;
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count();
    return static_cast<uint64_t>(static_cast<unsigned __int128>(ns) * kTimebaseHz / 1'000'000'000);
}

}  // namespace

void set_system_hooks(const SystemHooks& hooks) { g_hooks = hooks; }

uint64_t read_timebase(const PpcContext& ctx) { return host_ticks() + static_cast<uint64_t>(ctx.timebase_offset); }

uint32_t mfspr(PpcContext& ctx, uint32_t spr) { return ctx.spr[spr & 1023]; }

void mtspr(PpcContext& ctx, Memory& mem, uint32_t spr, uint32_t value) {
    if (spr == kSprTbl || spr == kSprTbu) {
        // One host sample, so the untouched half does not drift between read and write.
        const uint64_t now = host_ticks();
        uint64_t timebase = now + static_cast<uint64_t>(ctx.timebase_offset);
        timebase =
            spr == kSprTbl ? (timebase & ~0xFFFFFFFFull) | value : (timebase & 0xFFFFFFFFull) | (uint64_t{value} << 32);
        ctx.timebase_offset = static_cast<int64_t>(timebase - now);
        return;
    }
    ctx.spr[spr & 1023] = value;
    if (g_hooks.mtspr) g_hooks.mtspr(ctx, mem, spr, value);
}

uint32_t mftb(const PpcContext& ctx, uint32_t tbr) {
    const uint64_t timebase = read_timebase(ctx);
    return tbr == kTbrLower ? static_cast<uint32_t>(timebase) : static_cast<uint32_t>(timebase >> 32);
}

void mtmsr(PpcContext& ctx, Memory& mem, uint32_t value) {
    ctx.msr = value;
    if (g_hooks.mtmsr) g_hooks.mtmsr(ctx, mem, value);
}

void syscall(PpcContext& ctx, Memory& mem) {
    if (g_hooks.syscall) g_hooks.syscall(ctx, mem);
}

void rfi(PpcContext& ctx, Memory& mem) {
    if (g_hooks.rfi) g_hooks.rfi(ctx, mem);
}

void trap(PpcContext& ctx, Memory& mem, uint32_t pc) {
    if (g_hooks.trap) return g_hooks.trap(ctx, mem, pc);
    throw GuestFault(format_fault("trap instruction", pc, ctx.lr), pc);
}

uint32_t eciwx(PpcContext&, Memory&, uint32_t ea) {
    throw GuestFault(format_fault("eciwx is not supported", ea, 0), ea);
}

void ecowx(PpcContext&, Memory&, uint32_t ea, uint32_t value) {
    throw GuestFault(format_fault("ecowx is not supported", ea, value), ea);
}

void bad_branch(PpcContext&, Memory&, uint32_t from, uint32_t target) {
    throw GuestFault(format_fault("branch to an address outside lifted code", from, target), from);
}

void unsupported_instruction(PpcContext&, Memory&, uint32_t pc, uint32_t word) {
    throw GuestFault(format_fault("unsupported instruction", pc, word), pc);
}

}  // namespace redshell
