#pragma once

// Helpers for reading arguments and writing results in HLE handlers (PowerPC EABI:
// integer arguments in r3-r10, 64-bit values in aligned register pairs, results in r3/r4).

#include <cstdint>
#include <optional>
#include <string>

#include "redshell/context.h"
#include "redshell/memory.h"

namespace redshell::hle {

inline uint64_t pair(uint32_t high, uint32_t low) { return (uint64_t{high} << 32) | low; }

inline void return_u32(PpcContext& ctx, uint32_t value) { ctx.r[3] = value; }
inline void return_s32(PpcContext& ctx, int32_t value) { ctx.r[3] = static_cast<uint32_t>(value); }
inline void return_bool(PpcContext& ctx, bool value) { ctx.r[3] = value ? 1 : 0; }
inline void return_u64(PpcContext& ctx, uint64_t value) {
    ctx.r[3] = static_cast<uint32_t>(value >> 32);
    ctx.r[4] = static_cast<uint32_t>(value);
}

// A guest pointer HLE code may dereference: non-null (guest 0 aliases MEM1 physically)
// and backed by RAM for `size` bytes.
inline bool valid_guest_ptr(uint32_t address, uint32_t size) {
    return address != 0 && Memory::is_mapped(address, size);
}

// Reads a NUL-terminated guest string (at most `limit` bytes); empty for null or unmapped pointers.
std::string read_string(const Memory& mem, uint32_t address, size_t limit = 4096);
// Reads a string that must end within `capacity` bytes (terminator included); nullopt
// for null or unmapped pointers and for longer strings, which are rejected, not truncated.
std::optional<std::string> read_bounded_string(const Memory& mem, uint32_t address, size_t capacity);
// Writes `text` plus a terminator, truncated to `capacity` bytes including the terminator.
void write_string(Memory& mem, uint32_t address, const std::string& text, size_t capacity);
// Fills guest memory; false (and nothing written) for a null pointer or a range that is not RAM.
bool fill(Memory& mem, uint32_t address, uint32_t size, uint8_t value);

}  // namespace redshell::hle
