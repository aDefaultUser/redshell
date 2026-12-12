#include "redshell/memory.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace redshell {
namespace {

// 4 GiB of guest address space plus a guard so accesses at 0xFFFFFFFF stay inside.
constexpr size_t kReservation = (size_t{1} << 32) + 0x10000;
constexpr uint32_t kMem1Segments[] = {0x00000000u, 0x80000000u, 0xC0000000u};
constexpr uint32_t kMem2Segments[] = {0x10000000u, 0x90000000u, 0xD0000000u};

bool within(uint32_t address, uint32_t size, uint32_t base, uint32_t length) {
    return address >= base && uint64_t{address} - base + size <= length;
}

#ifdef _WIN32

// Windows has no MAP_FIXED, so the reservation is a placeholder (Windows 10 1803+) that
// is split around each region before a view or private pages replace that piece.
[[noreturn]] void fail(const char* what) {
    throw std::runtime_error(std::string("guest memory: ") + what + ": error " + std::to_string(GetLastError()));
}

using VirtualAlloc2Fn = PVOID(WINAPI*)(HANDLE, PVOID, SIZE_T, ULONG, ULONG, MEM_EXTENDED_PARAMETER*, ULONG);
using MapViewOfFile3Fn = PVOID(WINAPI*)(HANDLE, HANDLE, PVOID, ULONG64, SIZE_T, ULONG, ULONG,
                                        MEM_EXTENDED_PARAMETER*, ULONG);

// Resolved at run time: the import libraries of older SDKs and MinGW do not all carry them.
struct PlaceholderApi {
    VirtualAlloc2Fn virtual_alloc2 = nullptr;
    MapViewOfFile3Fn map_view_of_file3 = nullptr;
};

const PlaceholderApi& placeholder_api() {
    static const PlaceholderApi api = [] {
        PlaceholderApi resolved;
        if (HMODULE kernelbase = GetModuleHandleW(L"kernelbase.dll")) {
            resolved.virtual_alloc2 = reinterpret_cast<VirtualAlloc2Fn>(
                reinterpret_cast<void*>(GetProcAddress(kernelbase, "VirtualAlloc2")));
            resolved.map_view_of_file3 = reinterpret_cast<MapViewOfFile3Fn>(
                reinterpret_cast<void*>(GetProcAddress(kernelbase, "MapViewOfFile3")));
        }
        return resolved;
    }();
    return api;
}

// Carves [address, address + size) out of the placeholder that contains it.
void split_placeholder(uint8_t* base, uint32_t address, size_t size) {
    if (!VirtualFree(base + address, size, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) fail("split placeholder");
}

HANDLE create_backing(size_t size) {
    HANDLE section = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, static_cast<DWORD>(size),
                                       nullptr);
    if (section == nullptr) fail("CreateFileMapping");
    return section;
}

void map_view(uint8_t* base, uint32_t address, size_t size, HANDLE section) {
    split_placeholder(base, address, size);
    if (placeholder_api().map_view_of_file3(section, GetCurrentProcess(), base + address, 0, size,
                                            MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, nullptr, 0) == nullptr) {
        fail("MapViewOfFile3");
    }
}

// Private zero-filled pages: a 64 KiB placeholder (the allocation granularity) becomes a
// reservation of which the first `size` bytes are committed read/write.
void map_private(uint8_t* base, uint32_t address, size_t size) {
    constexpr size_t kGranule = 0x10000;
    split_placeholder(base, address, kGranule);
    if (placeholder_api().virtual_alloc2(GetCurrentProcess(), base + address, kGranule,
                                         MEM_RESERVE | MEM_REPLACE_PLACEHOLDER, PAGE_NOACCESS, nullptr,
                                         0) == nullptr) {
        fail("VirtualAlloc2");
    }
    if (VirtualAlloc(base + address, size, MEM_COMMIT, PAGE_READWRITE) == nullptr) fail("commit");
}

// Releases every view, private region and placeholder piece of the reservation. All
// pieces are listed before any is freed, so nothing another thread maps into a freed
// hole is ever touched. Tolerates a partially constructed Memory.
void release(uint8_t* base) {
    if (base == nullptr) return;
    struct Piece {
        void* allocation;
        bool view;
    };
    std::vector<Piece> pieces;
    for (uint8_t* at = base; at < base + kReservation;) {
        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQuery(at, &info, sizeof(info)) == 0) break;
        const bool new_allocation = pieces.empty() || pieces.back().allocation != info.AllocationBase;
        if (info.State != MEM_FREE && new_allocation) pieces.push_back({info.AllocationBase, info.Type == MEM_MAPPED});
        at = static_cast<uint8_t*>(info.BaseAddress) + info.RegionSize;
    }
    for (const Piece& piece : pieces) {
        if (piece.view) {
            UnmapViewOfFile(piece.allocation);
        } else {
            VirtualFree(piece.allocation, 0, MEM_RELEASE);
        }
    }
}

uint8_t* reserve() {
    const PlaceholderApi& api = placeholder_api();
    if (api.virtual_alloc2 == nullptr || api.map_view_of_file3 == nullptr) {
        throw std::runtime_error("guest memory: VirtualAlloc2/MapViewOfFile3 need Windows 10 version 1803 or later");
    }
    void* reservation = api.virtual_alloc2(GetCurrentProcess(), nullptr, kReservation,
                                           MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, nullptr, 0);
    if (reservation == nullptr) fail("reserve address space");
    return static_cast<uint8_t*>(reservation);
}

// The views keep the section alive, so the handle can be closed right away.
void map_ram_aliases(uint8_t* base, std::span<const uint32_t> segments, uint32_t size, const char*) {
    HANDLE section = create_backing(size);
    try {
        for (const uint32_t segment : segments) map_view(base, segment, size, section);
    } catch (...) {
        CloseHandle(section);
        throw;
    }
    CloseHandle(section);
}

void map_locked_cache(uint8_t* base) { map_private(base, Memory::kLockedCacheBase, Memory::kLockedCacheSize); }

void map_scratch(uint8_t* base, uint32_t block, size_t size) { map_private(base, block, size); }

#else

[[noreturn]] void fail(const char* what) {
    throw std::runtime_error(std::string("guest memory: ") + what + ": " + std::strerror(errno));
}

// An anonymous shared memory object, mapped once per alias.
int create_backing(const char* name, size_t size) {
#ifdef __APPLE__
    // No memfd_create: a POSIX shared memory object that is unlinked as soon as it exists.
    (void)name;
    static unsigned counter = 0;
    int fd = -1;
    for (int attempt = 0; fd < 0 && attempt < 64; ++attempt) {
        char unique[32];
        std::snprintf(unique, sizeof(unique), "/redshell-%d-%u", static_cast<int>(getpid()), counter++);
        fd = shm_open(unique, O_RDWR | O_CREAT | O_EXCL, 0600);
        if (fd >= 0) shm_unlink(unique);
        else if (errno != EEXIST) fail("shm_open");
    }
    if (fd < 0) fail("shm_open");
    fcntl(fd, F_SETFD, FD_CLOEXEC);
#else
    const int fd = memfd_create(name, MFD_CLOEXEC);
    if (fd < 0) fail("memfd_create");
#endif
    if (ftruncate(fd, static_cast<off_t>(size)) != 0) {
        const int saved = errno;
        close(fd);
        errno = saved;
        fail("ftruncate");
    }
    return fd;
}

void map_view(uint8_t* base, uint32_t address, size_t size, int fd) {
    void* view = mmap(base + address, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0);
    if (view == MAP_FAILED) fail("mmap view");
}

// Tolerates a partially constructed Memory.
void release(uint8_t* base) {
    if (base != nullptr) munmap(base, kReservation);
}

uint8_t* reserve() {
    void* reservation = mmap(nullptr, kReservation, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (reservation == MAP_FAILED) fail("reserve address space");
    return static_cast<uint8_t*>(reservation);
}

// The mappings keep the memory object alive, so the descriptor can be closed right away.
void map_ram_aliases(uint8_t* base, std::span<const uint32_t> segments, uint32_t size, const char* name) {
    const int fd = create_backing(name, size);
    try {
        for (const uint32_t segment : segments) map_view(base, segment, size, fd);
    } catch (...) {
        close(fd);
        throw;
    }
    close(fd);
}

void map_locked_cache(uint8_t* base) {
    if (mprotect(base + Memory::kLockedCacheBase, Memory::kLockedCacheSize, PROT_READ | PROT_WRITE) != 0) {
        fail("locked cache");
    }
}

void map_scratch(uint8_t* base, uint32_t block, size_t size) {
    if (mprotect(base + block, size, PROT_READ | PROT_WRITE) != 0) fail("hardware scratch");
}

#endif

}  // namespace

Memory::Memory() {
    base_ = reserve();
    // The destructor does not run when a constructor throws, so clean up here.
    try {
        map_ram_aliases(base_, kMem1Segments, kMem1Size, "redshell-mem1");
        map_ram_aliases(base_, kMem2Segments, kMem2Size, "redshell-mem2");
        map_locked_cache(base_);
    } catch (...) {
        release(base_);
        throw;
    }
}

void Memory::map_hardware_scratch() {
    if (hardware_scratch_mapped_) return;
    for (const uint32_t block : kHardwareBlocks) map_scratch(base_, block, kHardwareBlockSize);
    hardware_scratch_mapped_ = true;
}

Memory::~Memory() { release(base_); }

bool Memory::is_mapped(uint32_t address, uint32_t size) {
    for (const uint32_t segment : kMem1Segments) {
        if (within(address, size, segment, kMem1Size)) return true;
    }
    for (const uint32_t segment : kMem2Segments) {
        if (within(address, size, segment, kMem2Size)) return true;
    }
    return within(address, size, kLockedCacheBase, kLockedCacheSize);
}

void Memory::gather(uint64_t value, int size) {
    uint8_t bytes[8];
    for (int i = 0; i < size; ++i) bytes[i] = static_cast<uint8_t>(value >> (8 * (size - 1 - i)));
    gather_pipe_->insert(gather_pipe_->end(), bytes, bytes + size);
}

bool Memory::copy_in(uint32_t address, std::span<const uint8_t> bytes) {
    if (bytes.size() > UINT32_MAX || !is_mapped(address, static_cast<uint32_t>(bytes.size()))) return false;
    if (!bytes.empty()) std::memcpy(host(address), bytes.data(), bytes.size());
    return true;
}

bool Memory::copy_out(uint32_t address, std::span<uint8_t> bytes) const {
    if (bytes.size() > UINT32_MAX || !is_mapped(address, static_cast<uint32_t>(bytes.size()))) return false;
    if (!bytes.empty()) std::memcpy(bytes.data(), host(address), bytes.size());
    return true;
}

}  // namespace redshell
