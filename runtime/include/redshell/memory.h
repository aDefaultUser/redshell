#pragma once

// Flat big-endian guest memory.
//
// A 4 GiB host range is reserved so that host = base + guest_address for every
// 32-bit guest address. MEM1 (24 MiB) and MEM2 (64 MiB) are mapped at their
// cached (0x8/0x9), uncached (0xC/0xD) and physical (0x0/0x1) addresses, all
// aliasing the same pages (views of one shared memory object: a memfd on Linux, an
// unlinked POSIX shm object on macOS, a pagefile-backed section split out of a
// placeholder reservation on Windows). Everything else stays inaccessible, so a stray
// guest access faults instead of touching host memory.

#include <bit>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace redshell {

class Memory {
public:
    static constexpr uint32_t kMem1Base = 0x80000000;
    static constexpr uint32_t kMem1Size = 24u << 20;
    static constexpr uint32_t kMem2Base = 0x90000000;
    static constexpr uint32_t kMem2Size = 64u << 20;
    static constexpr uint32_t kLockedCacheBase = 0xE0000000;
    static constexpr uint32_t kLockedCacheSize = 16u << 10;

    Memory();
    ~Memory();
    Memory(const Memory&) = delete;
    Memory& operator=(const Memory&) = delete;

    uint8_t* host(uint32_t address) { return base_ + address; }
    const uint8_t* host(uint32_t address) const { return base_ + address; }

    // True when [address, address + size) is entirely backed by RAM.
    static bool is_mapped(uint32_t address, uint32_t size);

    uint8_t read8(uint32_t address) const { return base_[address]; }
    uint16_t read16(uint32_t address) const { return __builtin_bswap16(load<uint16_t>(address)); }
    uint32_t read32(uint32_t address) const { return __builtin_bswap32(load<uint32_t>(address)); }
    uint64_t read64(uint32_t address) const { return __builtin_bswap64(load<uint64_t>(address)); }
    float read_f32(uint32_t address) const { return std::bit_cast<float>(read32(address)); }
    double read_f64(uint32_t address) const { return std::bit_cast<double>(read64(address)); }

    // Narrow writes take the full register and keep the low bits, like stb/sth.
    void write8(uint32_t address, uint32_t value) {
        if (gathered(address)) [[unlikely]] return gather(value, 1);
        base_[address] = static_cast<uint8_t>(value);
    }
    void write16(uint32_t address, uint32_t value) {
        if (gathered(address)) [[unlikely]] return gather(value, 2);
        store(address, __builtin_bswap16(static_cast<uint16_t>(value)));
    }
    void write32(uint32_t address, uint32_t value) {
        if (gathered(address)) [[unlikely]] return gather(value, 4);
        store(address, __builtin_bswap32(value));
    }
    void write64(uint32_t address, uint64_t value) {
        if (gathered(address)) [[unlikely]] return gather(value, 8);
        store(address, __builtin_bswap64(value));
    }
    void write_f32(uint32_t address, float value) { write32(address, std::bit_cast<uint32_t>(value)); }
    void write_f64(uint32_t address, double value) { write64(address, std::bit_cast<uint64_t>(value)); }

    // Hardware register blocks (0xCC000000, 0xCD000000, 0xCD800000; 64 KiB each, which
    // includes the GX write-gather pipe at 0xCC008000) as zero-filled scratch pages.
    // Stores from lifted SDK code then land harmlessly; the HLE layer provides the
    // behaviour behind them. They are not RAM: is_mapped() stays false for them. Mapping
    // them again is a no-op.
    static constexpr uint32_t kHardwareBlocks[] = {0xCC000000, 0xCD000000, 0xCD800000};
    static constexpr uint32_t kHardwareBlockSize = 64u << 10;
    void map_hardware_scratch();

    // The GX write-gather pipe. With a sink attached, every store to its page is appended
    // to the sink in guest (big-endian) byte order, so the command stream lifted GX code
    // writes reaches the command processor verbatim. Without one, stores land in the
    // scratch page as before.
    static constexpr uint32_t kGatherPipe = 0xCC008000;
    void attach_gather_pipe(std::vector<uint8_t>* sink) { gather_pipe_ = sink; }
    std::vector<uint8_t>* gather_pipe() const { return gather_pipe_; }

    // Bounds-checked bulk copies for loaders and devices; return false if unmapped.
    bool copy_in(uint32_t address, std::span<const uint8_t> bytes);
    bool copy_out(uint32_t address, std::span<uint8_t> bytes) const;

private:
    bool gathered(uint32_t address) const {
        return (address & 0xFFFFF000u) == kGatherPipe && gather_pipe_ != nullptr;
    }
    // Appends the low `size` bytes of `value`, most significant first. Out of line and
    // cold so the check stays small at the many inlined store sites.
    [[gnu::noinline, gnu::cold]] void gather(uint64_t value, int size);

    template <typename T>
    T load(uint32_t address) const {
        T value;
        std::memcpy(&value, base_ + address, sizeof(T));
        return value;
    }
    template <typename T>
    void store(uint32_t address, T value) {
        std::memcpy(base_ + address, &value, sizeof(T));
    }

    uint8_t* base_ = nullptr;
    bool hardware_scratch_mapped_ = false;
    std::vector<uint8_t>* gather_pipe_ = nullptr;
};

}  // namespace redshell
