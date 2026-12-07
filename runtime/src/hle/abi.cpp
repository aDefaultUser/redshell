#include "hle/abi.h"

#include <algorithm>
#include <cstring>

namespace redshell::hle {

std::string read_string(const Memory& mem, uint32_t address, size_t limit) {
    std::string text;
    if (address == 0) return text;
    for (size_t i = 0; i < limit; ++i) {
        const uint32_t at = address + static_cast<uint32_t>(i);
        if (!Memory::is_mapped(at, 1)) break;
        const char c = static_cast<char>(mem.read8(at));
        if (c == '\0') break;
        text.push_back(c);
    }
    return text;
}

std::optional<std::string> read_bounded_string(const Memory& mem, uint32_t address, size_t capacity) {
    std::string text;
    if (address == 0) return std::nullopt;
    for (size_t i = 0; i < capacity; ++i) {
        const uint32_t at = address + static_cast<uint32_t>(i);
        if (!Memory::is_mapped(at, 1)) return std::nullopt;
        const char c = static_cast<char>(mem.read8(at));
        if (c == '\0') return text;
        text.push_back(c);
    }
    return std::nullopt;
}

void write_string(Memory& mem, uint32_t address, const std::string& text, size_t capacity) {
    if (capacity == 0 || capacity > UINT32_MAX || !valid_guest_ptr(address, static_cast<uint32_t>(capacity))) return;
    const size_t length = std::min(text.size(), capacity - 1);
    std::memcpy(mem.host(address), text.data(), length);
    mem.write8(address + static_cast<uint32_t>(length), 0);
}

bool fill(Memory& mem, uint32_t address, uint32_t size, uint8_t value) {
    if (!valid_guest_ptr(address, size)) return false;
    if (size != 0) std::memset(mem.host(address), value, size);
    return true;
}

}  // namespace redshell::hle
