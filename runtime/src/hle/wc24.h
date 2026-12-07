#pragma once

// WiiConnect24 system files. On a console, IOS's KD module keeps the WiiConnect24
// configuration, mailboxes, friend lists and download task list under
// /shared2/wc24, and the NWC24 library refuses to open without them. Games that
// register download tasks (Mario Kart Wii does when it creates its save file)
// then fail with a NAND error. A fresh virtual NAND gets an empty, offline set.

#include <filesystem>

namespace redshell::hle {

// Creates any missing WiiConnect24 file under the host directory backing the NAND root.
void seed_wc24_files(const std::filesystem::path& nand_root);

}  // namespace redshell::hle
