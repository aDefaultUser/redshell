#include "redshell/memory.h"

#include <sys/mman.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <stdexcept>
#include <string>

namespace redshell {
namespace {

// 4 GiB of guest address space plus a guard so accesses at 0xFFFFFFFF stay inside.
constexpr size_t kReservation = (size_t{1} << 32) + 0x10000;

[[noreturn]] void fail(const char* what) {
    throw std::runtime_error(std::string("guest memory: ") + what + ": " + std::strerror(errno));
}

int create_backing(const char* name, size_t size) {
    const int fd = memfd_create(name, MFD_CLOEXEC);
    if (fd < 0) fail("memfd_create");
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

// Tolerates a partially constructed Memory: unset members are nullptr / -1.
void release(uint8_t* base, int mem1_fd, int mem2_fd) {
    if (base != nullptr) munmap(base, kReservation);
    if (mem1_fd >= 0) close(mem1_fd);
    if (mem2_fd >= 0) close(mem2_fd);
}

bool within(uint32_t address, uint32_t size, uint32_t base, uint32_t length) {
    return address >= base && uint64_t{address} - base + size <= length;
}

}  // namespace

Memory::Memory() {
    void* reservation = mmap(nullptr, kReservation, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (reservation == MAP_FAILED) fail("reserve address space");
    base_ = static_cast<uint8_t*>(reservation);
    // The destructor does not run when a constructor throws, so clean up here.
    try {
        mem1_fd_ = create_backing("redshell-mem1", kMem1Size);
        mem2_fd_ = create_backing("redshell-mem2", kMem2Size);
        for (const uint32_t segment : {0x00000000u, 0x80000000u, 0xC0000000u})
            map_view(base_, segment, kMem1Size, mem1_fd_);
        for (const uint32_t segment : {0x10000000u, 0x90000000u, 0xD0000000u})
            map_view(base_, segment, kMem2Size, mem2_fd_);
        if (mprotect(base_ + kLockedCacheBase, kLockedCacheSize, PROT_READ | PROT_WRITE) != 0) fail("locked cache");
    } catch (...) {
        release(base_, mem1_fd_, mem2_fd_);
        throw;
    }
}

void Memory::map_hardware_scratch() {
    for (const uint32_t block : kHardwareBlocks) {
        if (mprotect(base_ + block, kHardwareBlockSize, PROT_READ | PROT_WRITE) != 0) fail("hardware scratch");
    }
}

Memory::~Memory() { release(base_, mem1_fd_, mem2_fd_); }

bool Memory::is_mapped(uint32_t address, uint32_t size) {
    for (const uint32_t segment : {0x00000000u, 0x80000000u, 0xC0000000u}) {
        if (within(address, size, segment, kMem1Size)) return true;
    }
    for (const uint32_t segment : {0x10000000u, 0x90000000u, 0xD0000000u}) {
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
