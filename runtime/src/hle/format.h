#pragma once

// printf-style formatting of guest format strings with guest variadic arguments,
// for OSReport/OSPanic and friends.

#include <cstdint>
#include <string>

#include "redshell/context.h"
#include "redshell/memory.h"

namespace redshell::hle {

// Source of variadic arguments following the EABI rules: up to eight integer
// registers (r3-r10), eight float registers (f1-f8), then the overflow area.
class GuestArgs {
public:
    // Arguments of a variadic call: the first variadic one is in register r`first_gpr`.
    static GuestArgs from_call(const PpcContext& ctx, const Memory& mem, uint32_t first_gpr);
    // Arguments described by a guest va_list (struct __va_list_tag).
    static GuestArgs from_va_list(const Memory& mem, uint32_t va_list);

    uint32_t next_u32();
    uint64_t next_u64();
    double next_double();

private:
    GuestArgs(const Memory& mem) : mem_(mem) {}
    uint32_t gpr(uint32_t index) const;
    double fpr(uint32_t index) const;
    uint32_t overflow_u32();

    const Memory& mem_;
    const PpcContext* ctx_ = nullptr;  // registers come from here, or from save_area_
    uint32_t save_area_ = 0;
    uint32_t next_gpr_ = 0;  // index from r3
    uint32_t next_fpr_ = 0;  // index from f1
    uint32_t overflow_ = 0;
};

std::string format_guest(const Memory& mem, const std::string& format, GuestArgs& args);

}  // namespace redshell::hle
