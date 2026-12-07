#pragma once

// System-level behaviour the lifted code delegates to the runtime: SPRs that
// need side effects, the time base, syscalls/exceptions and guest faults.

#include <cstdint>
#include <stdexcept>
#include <string>

#include "redshell/context.h"

namespace redshell {

class Memory;

// Raised for traps, unknown branch targets and unsupported instructions.
class GuestFault : public std::runtime_error {
public:
    GuestFault(const std::string& message, uint32_t address) : std::runtime_error(message), address_(address) {}
    uint32_t address() const { return address_; }

private:
    uint32_t address_;
};

// Optional overrides; a null member keeps the default behaviour.
struct SystemHooks {
    void (*syscall)(PpcContext&, Memory&) = nullptr;
    void (*rfi)(PpcContext&, Memory&) = nullptr;
    void (*trap)(PpcContext&, Memory&, uint32_t pc) = nullptr;
    void (*mtspr)(PpcContext&, Memory&, uint32_t spr, uint32_t value) = nullptr;
    void (*mtmsr)(PpcContext&, Memory&, uint32_t value) = nullptr;
    // Source of the time base in ticks (default: host monotonic clock plus the
    // context's offset). With a source, mtspr TBL/TBU goes to `set_timebase`.
    uint64_t (*timebase)() = nullptr;
    void (*set_timebase)(uint64_t value) = nullptr;
};
void set_system_hooks(const SystemHooks& hooks);

// Called before the runtime raises a GuestFault, while the faulting guest call chain
// is still on the host stack, so diagnostics can print it.
void set_fault_reporter(void (*reporter)(const char* message, uint32_t address));
void report_fault(const char* message, uint32_t address);

// Broadway's time base ticks at a quarter of the 243 MHz bus clock.
inline constexpr uint64_t kTimebaseHz = 243'000'000 / 4;
uint64_t read_timebase(const PpcContext& ctx);

// SPRs without a dedicated PpcContext field are CPU-wide, shared by every context.
// Zeroes them, as at power on, so one session or test does not see another's state.
void reset_sprs();
uint32_t mfspr(PpcContext& ctx, uint32_t spr);
void mtspr(PpcContext& ctx, Memory& mem, uint32_t spr, uint32_t value);
uint32_t mftb(const PpcContext& ctx, uint32_t tbr);
void mtmsr(PpcContext& ctx, Memory& mem, uint32_t value);
void syscall(PpcContext& ctx, Memory& mem);
void rfi(PpcContext& ctx, Memory& mem);
void trap(PpcContext& ctx, Memory& mem, uint32_t pc);
uint32_t eciwx(PpcContext& ctx, Memory& mem, uint32_t ea);
void ecowx(PpcContext& ctx, Memory& mem, uint32_t ea, uint32_t value);

[[noreturn]] void bad_branch(PpcContext& ctx, Memory& mem, uint32_t from, uint32_t target);
[[noreturn]] void unsupported_instruction(PpcContext& ctx, Memory& mem, uint32_t pc, uint32_t word);

}  // namespace redshell
