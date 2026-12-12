#include <gtest/gtest.h>

#include <array>

#include "redshell/memory.h"

using redshell::Memory;

TEST(Memory, StoresBigEndian) {
    Memory mem;
    mem.write32(0x80001000, 0x11223344);
    EXPECT_EQ(mem.read8(0x80001000), 0x11);
    EXPECT_EQ(mem.read8(0x80001003), 0x44);
    EXPECT_EQ(mem.read16(0x80001002), 0x3344);
    mem.write16(0x80001010, 0xABCDEF);  // only the low halfword is stored
    EXPECT_EQ(mem.read16(0x80001010), 0xCDEF);
    mem.write64(0x80001020, 0x0102030405060708ull);
    EXPECT_EQ(mem.read32(0x80001020), 0x01020304u);
    EXPECT_EQ(mem.read32(0x80001024), 0x05060708u);
    mem.write32(0x80001031, 0xCAFEBABE);  // unaligned accesses work
    EXPECT_EQ(mem.read32(0x80001031), 0xCAFEBABEu);
}

TEST(Memory, FloatsRoundTripBitExactly) {
    Memory mem;
    mem.write_f32(0x80002000, 1.5f);
    EXPECT_EQ(mem.read32(0x80002000), 0x3FC00000u);
    mem.write_f64(0x80002008, -2.25);
    EXPECT_EQ(mem.read64(0x80002008), 0xC002000000000000ull);
    EXPECT_EQ(mem.read_f64(0x80002008), -2.25);
}

TEST(Memory, CachedUncachedAndPhysicalAddressesAlias) {
    Memory mem;
    mem.write32(0x80003000, 0xDEADBEEF);
    EXPECT_EQ(mem.read32(0xC0003000), 0xDEADBEEFu);
    EXPECT_EQ(mem.read32(0x00003000), 0xDEADBEEFu);
    mem.write32(0xD0100000, 0x12345678);
    EXPECT_EQ(mem.read32(0x90100000), 0x12345678u);
    EXPECT_EQ(mem.read32(0x10100000), 0x12345678u);
    // Ends of MEM1 and MEM2 are usable.
    mem.write32(0x80000000 + Memory::kMem1Size - 4, 1);
    mem.write32(0x90000000 + Memory::kMem2Size - 4, 2);
    EXPECT_EQ(mem.read32(0xC0000000 + Memory::kMem1Size - 4), 1u);
    EXPECT_EQ(mem.read32(0xD0000000 + Memory::kMem2Size - 4), 2u);
}

TEST(Memory, ReportsMappedRangesAndChecksCopies) {
    Memory mem;
    EXPECT_TRUE(Memory::is_mapped(0x80000000, Memory::kMem1Size));
    EXPECT_FALSE(Memory::is_mapped(0x80000000, Memory::kMem1Size + 1));
    EXPECT_FALSE(Memory::is_mapped(0x81800000, 4));
    EXPECT_TRUE(Memory::is_mapped(0xE0000000, 4));
    EXPECT_FALSE(Memory::is_mapped(0xCC000000, 4));  // hardware registers are not RAM

    const std::array<uint8_t, 4> bytes{1, 2, 3, 4};
    EXPECT_TRUE(mem.copy_in(0x80004000, bytes));
    EXPECT_EQ(mem.read32(0x80004000), 0x01020304u);
    EXPECT_FALSE(mem.copy_in(0x817FFFFE, bytes));
    std::array<uint8_t, 4> out{};
    EXPECT_TRUE(mem.copy_out(0xC0004000, out));
    EXPECT_EQ(out, bytes);
}

TEST(Memory, EmptyCopiesSucceedWithoutTouchingMemory) {
    Memory mem;
    EXPECT_TRUE(mem.copy_in(0x80004000, std::span<const uint8_t>{}));
    EXPECT_TRUE(mem.copy_out(0x80004000, std::span<uint8_t>{}));
    EXPECT_FALSE(mem.copy_in(0x50000000, std::span<const uint8_t>{}));  // still rejects unmapped addresses
}

TEST(MemoryDeathTest, UnmappedAccessFaultsInsteadOfCorruptingHostMemory) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    Memory mem;
    EXPECT_DEATH(
        {
            volatile uint32_t sink = mem.read32(0x50000000);
            (void)sink;
        },
        "");
}

TEST(Memory, HardwareScratchPagesAcceptStoresButAreNotRam) {
    Memory mem;
    mem.map_hardware_scratch();
    mem.write32(0xCC008000, 0x61000000);  // GX write-gather pipe
    mem.write16(0xCD006C00, 0x1234);
    EXPECT_EQ(mem.read16(0xCD006C00), 0x1234u);
    EXPECT_EQ(mem.read32(0xCD800000 + Memory::kHardwareBlockSize - 4), 0u);
    EXPECT_FALSE(Memory::is_mapped(0xCC008000, 4));
    mem.map_hardware_scratch();  // mapping again keeps the contents
    EXPECT_EQ(mem.read16(0xCD006C00), 0x1234u);
}

TEST(Memory, LockedCacheIsPrivateRamAndInstancesAreIndependent) {
    Memory first;
    first.write32(Memory::kLockedCacheBase, 0xAABBCCDD);
    first.write32(Memory::kLockedCacheBase + Memory::kLockedCacheSize - 4, 7);
    EXPECT_EQ(first.read32(Memory::kLockedCacheBase), 0xAABBCCDDu);
    EXPECT_EQ(first.read32(Memory::kLockedCacheBase + Memory::kLockedCacheSize - 4), 7u);
    first.write32(0x80005000, 1);
    {
        Memory second;
        EXPECT_EQ(second.read32(0x80005000), 0u);
        EXPECT_EQ(second.read32(Memory::kLockedCacheBase), 0u);
        second.write32(0xC0005000, 2);
        EXPECT_EQ(second.read32(0x00005000), 2u);
    }
    EXPECT_EQ(first.read32(0xC0005000), 1u);
}

TEST(Memory, ReleasesItsReservationForTheNextInstance) {
    // Each instance reserves 4 GiB; leaking reservations or views would fail or slow this down.
    for (int i = 0; i < 16; ++i) {
        Memory mem;
        mem.map_hardware_scratch();
        mem.write32(0x90000000 + Memory::kMem2Size - 4, static_cast<uint32_t>(i));
        EXPECT_EQ(mem.read32(0x10000000 + Memory::kMem2Size - 4), static_cast<uint32_t>(i));
    }
}
