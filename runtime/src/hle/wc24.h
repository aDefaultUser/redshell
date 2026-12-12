#pragma once

// WiiConnect24 system files. On a console, IOS's KD module keeps the WiiConnect24
// configuration, mailboxes, friend lists and download task list under
// /shared2/wc24, and the NWC24 library refuses to open without them. Games that
// register download tasks (Mario Kart Wii does when it creates its save file)
// then fail with a NAND error. A fresh virtual NAND gets an empty, offline set.
//
// The configuration also holds the console's Wii number (the NWC24 user ID), which
// online services send as its friend code. It is generated once, the way KD does, and
// recorded as registered.

#include <cstdint>
#include <filesystem>
#include <optional>

namespace redshell::hle {

inline constexpr uint32_t kNwc24StageRegistered = 2;  // NWC24_IDCS_REGISTERED
inline constexpr uint64_t kNwc24MaxUserId = 9'999'999'999'999'999;

// KD's Wii number: the console's device ID, a generation counter, the hardware model
// (1: RVL) and the area (2: Europe), scrambled with a CRC; nullopt if the result does not
// fit 16 decimal digits.
std::optional<uint64_t> make_nwc24_user_id(uint32_t device_id, uint16_t counter, uint8_t model, uint8_t area);
// The check NWC24 applies to a Wii number (its CRC).
bool valid_nwc24_user_id(uint64_t user_id);

// Creates any missing WiiConnect24 file under the host directory backing the NAND root
// and makes sure the configuration has a registered Wii number: one it already has is
// kept, otherwise one is generated from `device_id`. Returns the Wii number.
uint64_t seed_wc24_files(const std::filesystem::path& nand_root, uint32_t device_id, uint8_t area);

}  // namespace redshell::hle
