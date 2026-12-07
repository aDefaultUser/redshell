#include "redshell/hooks.h"

#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>

#include "redshell/memory.h"

namespace redshell {
namespace {

SystemHooks g_hooks;
// SPRs without a dedicated context field (HID0-4, DMA_U/L, WPAR, SPRGx, ...) belong to
// the one CPU, not to a guest thread: an OS context switch leaves them alone, so a
// locked cache enabled on one thread stays enabled for the others.
std::array<uint32_t, 1024> g_spr{};
void (*g_fault_reporter)(const char*, uint32_t) = nullptr;

constexpr uint32_t kSprTbl = 284;  // write-only time base lower
constexpr uint32_t kSprTbu = 285;  // write-only time base upper
constexpr uint32_t kTbrLower = 268;
constexpr uint32_t kSprDmaU = 922;
constexpr uint32_t kSprDmaL = 923;

// DMA_L fields: the locked cache address, load (RAM to cache) versus store, the low two
// bits of the block count and the trigger. DMA_U holds the physical RAM address and the
// high five bits of the count.
constexpr uint32_t kDmaAddressMask = 0xFFFFFFE0;
constexpr uint32_t kDmaLoad = 0x10;
constexpr uint32_t kDmaTrigger = 0x2;
constexpr uint32_t kCacheBlock = 32;

std::string format_fault(const char* what, uint32_t a, uint32_t b) {
    char message[128];
    std::snprintf(message, sizeof(message), "%s (%08X, %08X)", what, a, b);
    return message;
}

uint64_t host_clock() {
    static const auto start = std::chrono::steady_clock::now();
    const auto elapsed = std::chrono::steady_clock::now() - start;
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count();
    return static_cast<uint64_t>(static_cast<unsigned __int128>(ns) * kTimebaseHz / 1'000'000'000);
}

[[noreturn]] void raise_fault(const std::string& message, uint32_t address) {
    report_fault(message.c_str(), address);
    throw GuestFault(message, address);
}

// Runs a locked cache DMA command the moment it is triggered, so the queue that
// LCQueueLength reads from HID2 is always empty. A block count of 0 means 128.
void run_locked_cache_dma(Memory& mem) {
    const uint32_t upper = g_spr[kSprDmaU];
    const uint32_t lower = g_spr[kSprDmaL];
    const uint32_t count = (upper & 0x1F) << 2 | (lower >> 2 & 0x3);
    const uint32_t blocks = count == 0 ? 128 : count;
    const uint32_t size = blocks * kCacheBlock;
    const uint32_t ram = upper & kDmaAddressMask;
    const uint32_t cache = lower & kDmaAddressMask;
    const bool in_cache = cache >= Memory::kLockedCacheBase &&
                          uint64_t{cache} - Memory::kLockedCacheBase + size <= Memory::kLockedCacheSize;
    // is_mapped() also accepts the locked cache, but the RAM side must be MEM1 or MEM2:
    // a cache-to-cache transfer would be an overlapping memcpy.
    const bool ram_in_cache = ram - Memory::kLockedCacheBase < Memory::kLockedCacheSize;
    if (!in_cache || ram_in_cache || !Memory::is_mapped(ram, size)) {
        g_spr[kSprDmaL] = lower & ~kDmaTrigger;
        raise_fault(format_fault("locked cache DMA outside memory", ram, cache), cache);
    }
    if (lower & kDmaLoad) {
        std::memcpy(mem.host(cache), mem.host(ram), size);
    } else {
        std::memcpy(mem.host(ram), mem.host(cache), size);
    }
    g_spr[kSprDmaL] = lower & ~kDmaTrigger;
}

}  // namespace

void set_fault_reporter(void (*reporter)(const char*, uint32_t)) { g_fault_reporter = reporter; }

void report_fault(const char* message, uint32_t address) {
    if (g_fault_reporter) g_fault_reporter(message, address);
}

void set_system_hooks(const SystemHooks& hooks) { g_hooks = hooks; }

uint64_t read_timebase(const PpcContext& ctx) {
    if (g_hooks.timebase) return g_hooks.timebase();
    return host_clock() + static_cast<uint64_t>(ctx.timebase_offset);
}

void reset_sprs() { g_spr.fill(0); }

uint32_t mfspr(PpcContext&, uint32_t spr) { return g_spr[spr & 1023]; }

void mtspr(PpcContext& ctx, Memory& mem, uint32_t spr, uint32_t value) {
    spr &= 1023;
    if (spr == kSprTbl || spr == kSprTbu) {
        const auto replace_half = [spr, value](uint64_t timebase) {
            return spr == kSprTbl ? (timebase & ~0xFFFFFFFFull) | value
                                  : (timebase & 0xFFFFFFFFull) | (uint64_t{value} << 32);
        };
        if (g_hooks.timebase) {
            if (g_hooks.set_timebase) g_hooks.set_timebase(replace_half(g_hooks.timebase()));
            return;
        }
        // One host sample, so the untouched half does not drift between read and write.
        const uint64_t now = host_clock();
        ctx.timebase_offset = static_cast<int64_t>(replace_half(now + static_cast<uint64_t>(ctx.timebase_offset)) - now);
        return;
    }
    g_spr[spr] = value;
    if (spr == kSprDmaL && (value & kDmaTrigger)) run_locked_cache_dma(mem);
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
    raise_fault(format_fault("trap instruction", pc, ctx.lr), pc);
}

uint32_t eciwx(PpcContext&, Memory&, uint32_t ea) {
    raise_fault(format_fault("eciwx is not supported", ea, 0), ea);
}

void ecowx(PpcContext&, Memory&, uint32_t ea, uint32_t value) {
    raise_fault(format_fault("ecowx is not supported", ea, value), ea);
}

void bad_branch(PpcContext&, Memory&, uint32_t from, uint32_t target) {
    raise_fault(format_fault("branch to an address outside lifted code", from, target), from);
}

void unsupported_instruction(PpcContext&, Memory&, uint32_t pc, uint32_t word) {
    raise_fault(format_fault("unsupported instruction", pc, word), pc);
}

}  // namespace redshell
