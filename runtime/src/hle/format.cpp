#include "hle/format.h"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <string_view>

#include "hle/abi.h"

namespace redshell::hle {

GuestArgs GuestArgs::from_call(const PpcContext& ctx, const Memory& mem, uint32_t first_gpr) {
    GuestArgs args(mem);
    args.ctx_ = &ctx;
    args.next_gpr_ = first_gpr - 3;
    // The caller's parameter save area starts 8 bytes above its stack pointer. A null or
    // wrapping stack pointer has none (0 reads as zero, not as physical memory).
    args.overflow_ = ctx.r[1] != 0 && ctx.r[1] <= UINT32_MAX - 8 ? ctx.r[1] + 8 : 0;
    return args;
}

GuestArgs GuestArgs::from_va_list(const Memory& mem, uint32_t va_list) {
    GuestArgs args(mem);
    // An unreadable va_list yields zero for every argument.
    if (va_list == 0 || !Memory::is_mapped(va_list, 12)) return args;
    args.next_gpr_ = mem.read8(va_list);
    args.next_fpr_ = mem.read8(va_list + 1);
    args.overflow_ = mem.read32(va_list + 4);
    args.save_area_ = mem.read32(va_list + 8);
    return args;
}

uint32_t GuestArgs::gpr(uint32_t index) const {
    if (ctx_) return ctx_->r[3 + index];
    const uint32_t at = save_area_ + 4 * index;
    return save_area_ != 0 && Memory::is_mapped(at, 4) ? mem_.read32(at) : 0;
}

double GuestArgs::fpr(uint32_t index) const {
    if (ctx_) return ctx_->f[1 + index].ps0;
    const uint32_t at = save_area_ + 32 + 8 * index;
    return save_area_ != 0 && Memory::is_mapped(at, 8) ? mem_.read_f64(at) : 0.0;
}

namespace {

// 8-byte aligns an overflow pointer, keeping null and anything that would wrap null.
uint32_t align_overflow(uint32_t at) { return at == 0 || at > UINT32_MAX - 7 ? 0 : (at + 7) & ~7u; }

}  // namespace

uint32_t GuestArgs::overflow_u32() {
    // A null overflow area stays null: advancing it would read low memory, and so would
    // wrapping past the top of the address space.
    if (overflow_ == 0) return 0;
    const uint32_t value = Memory::is_mapped(overflow_, 4) ? mem_.read32(overflow_) : 0;
    overflow_ = overflow_ <= UINT32_MAX - 4 ? overflow_ + 4 : 0;
    return value;
}

uint32_t GuestArgs::next_u32() { return next_gpr_ < 8 ? gpr(next_gpr_++) : overflow_u32(); }

uint64_t GuestArgs::next_u64() {
    // 64-bit values use an aligned register pair (r3/r4, r5/r6, ...) or 8-byte aligned memory.
    next_gpr_ += next_gpr_ & 1;
    if (next_gpr_ < 8) {
        const uint64_t value = pair(gpr(next_gpr_), gpr(next_gpr_ + 1));
        next_gpr_ += 2;
        return value;
    }
    overflow_ = align_overflow(overflow_);
    const uint64_t high = overflow_u32();
    return (high << 32) | overflow_u32();
}

double GuestArgs::next_double() {
    if (next_fpr_ < 8) return fpr(next_fpr_++);
    overflow_ = align_overflow(overflow_);
    const uint64_t high = overflow_u32();
    return std::bit_cast<double>((high << 32) | overflow_u32());
}

namespace {

// Widths and precisions beyond this are clamped, keeping every conversion in the buffer.
constexpr int64_t kMaxField = 256;

struct Spec {
    bool left = false, plus = false, space = false, alt = false, zero = false;
    int64_t width = -1;      // -1: none
    int64_t precision = -1;  // -1: none
    int longs = 0;
    int shorts = 0;  // "h" narrows to short, "hh" to char
};

// Narrows an integer argument as the "h" and "hh" length modifiers do.
uint32_t narrow(const Spec& spec, uint32_t value, bool is_signed) {
    if (spec.longs > 0 || spec.shorts == 0) return value;
    if (spec.shorts == 1) {
        return is_signed ? static_cast<uint32_t>(static_cast<int16_t>(value)) : static_cast<uint16_t>(value);
    }
    return is_signed ? static_cast<uint32_t>(static_cast<int8_t>(value)) : static_cast<uint8_t>(value);
}

// Builds a host printf conversion from the parts the guest conversion may legally use,
// so no undefined combination (like "%#s" or "%0c") ever reaches snprintf.
std::string host_spec(const Spec& spec, std::string_view allowed_flags, bool precision_allowed, std::string_view tail) {
    std::string out = "%";
    const auto add = [&](bool set, char flag) {
        if (set && allowed_flags.find(flag) != std::string_view::npos) out += flag;
    };
    add(spec.left, '-');
    add(spec.plus, '+');
    add(spec.space && !spec.plus, ' ');
    add(spec.alt, '#');
    add(spec.zero && !spec.left, '0');
    if (spec.width >= 0) out += std::to_string(std::min(spec.width, kMaxField));
    if (precision_allowed && spec.precision >= 0) out += "." + std::to_string(std::min(spec.precision, kMaxField));
    out += tail;
    return out;
}

}  // namespace

std::string format_guest(const Memory& mem, const std::string& format, GuestArgs& args) {
    std::string out;
    char buffer[1024];
    for (size_t i = 0; i < format.size(); ++i) {
        if (format[i] != '%') {
            out.push_back(format[i]);
            continue;
        }
        // One conversion: %[flags][width][.precision][length]conversion.
        Spec spec;
        size_t j = i + 1;
        for (; j < format.size(); ++j) {
            const char c = format[j];
            if (c == '-') spec.left = true;
            else if (c == '+') spec.plus = true;
            else if (c == ' ') spec.space = true;
            else if (c == '#') spec.alt = true;
            else if (c == '0') spec.zero = true;
            else break;
        }
        // A number, "*" (taken from the arguments), or nothing (-1).
        auto take_number = [&](bool is_width) -> int64_t {
            if (j < format.size() && format[j] == '*') {
                ++j;
                const int64_t value = static_cast<int32_t>(args.next_u32());
                if (value >= 0) return value;
                // A negative "*" width means left-justified; a negative precision means none.
                if (!is_width) return -1;
                spec.left = true;
                return -value;
            }
            int64_t value = -1;
            for (; j < format.size() && format[j] >= '0' && format[j] <= '9'; ++j) {
                value = std::min<int64_t>(std::max<int64_t>(value, 0) * 10 + (format[j] - '0'), kMaxField);
            }
            return value;
        };
        spec.width = take_number(true);
        if (j < format.size() && format[j] == '.') {
            ++j;
            const bool from_args = j < format.size() && format[j] == '*';
            const int64_t precision = take_number(false);
            spec.precision = precision >= 0 ? precision : from_args ? -1 : 0;  // a bare "." means 0
        }
        for (; j < format.size() && std::string_view("hlLqjzt").find(format[j]) != std::string_view::npos; ++j) {
            if (format[j] == 'l' || format[j] == 'L') ++spec.longs;
            if (format[j] == 'q') spec.longs = 2;  // BSD quad: long long
            if (format[j] == 'h') ++spec.shorts;
        }
        if (j >= format.size()) break;
        const char conversion = format[j];
        const std::string raw = format.substr(i, j + 1 - i);
        i = j;
        buffer[0] = '\0';
        int written = 0;
        switch (conversion) {
            case 'd':
            case 'i':
                if (spec.longs >= 2) {
                    written = std::snprintf(buffer, sizeof(buffer), host_spec(spec, "-+ 0", true, "lld").c_str(),
                                            static_cast<long long>(args.next_u64()));
                } else {
                    written = std::snprintf(buffer, sizeof(buffer), host_spec(spec, "-+ 0", true, "d").c_str(),
                                            static_cast<int32_t>(narrow(spec, args.next_u32(), true)));
                }
                break;
            case 'u':
            case 'x':
            case 'X':
            case 'o': {
                const std::string_view flags = conversion == 'u' ? "-0" : "-#0";
                if (spec.longs >= 2) {
                    written = std::snprintf(buffer, sizeof(buffer),
                                            host_spec(spec, flags, true, std::string("ll") + conversion).c_str(),
                                            static_cast<unsigned long long>(args.next_u64()));
                } else {
                    written = std::snprintf(buffer, sizeof(buffer),
                                            host_spec(spec, flags, true, std::string(1, conversion)).c_str(),
                                            narrow(spec, args.next_u32(), false));
                }
                break;
            }
            case 'c':
                written = std::snprintf(buffer, sizeof(buffer), host_spec(spec, "-", false, "c").c_str(),
                                        static_cast<int>(args.next_u32() & 0xFF));
                break;
            case 'p':
                written = std::snprintf(buffer, sizeof(buffer), "0x%08X", args.next_u32());
                break;
            case 's':
                written = std::snprintf(buffer, sizeof(buffer), host_spec(spec, "-", true, "s").c_str(),
                                        read_string(mem, args.next_u32(), 400).c_str());
                break;
            case 'f':
            case 'F':
            case 'e':
            case 'E':
            case 'g':
            case 'G':
            case 'a':
            case 'A':
                written = std::snprintf(buffer, sizeof(buffer),
                                        host_spec(spec, "-+ #0", true, std::string(1, conversion)).c_str(),
                                        args.next_double());
                break;
            case 'n':
                args.next_u32();  // never written: guest pointers are not host pointers
                break;
            case '%':
                out.push_back('%');
                break;
            default:
                out += raw;  // not a conversion: copied as written
                break;
        }
        if (written > 0) out += buffer;
    }
    return out;
}

}  // namespace redshell::hle
