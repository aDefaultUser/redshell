#include "hle/wc24.h"

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <stdexcept>
#include <system_error>
#include <vector>

namespace redshell::hle {
namespace {

namespace fs = std::filesystem;

// Layouts, as the NWC24 library validates them (all fields big-endian).
constexpr uint32_t kConfigMagic = 0x57634366;  // "WcCf"
constexpr uint32_t kConfigVersion = 8;
constexpr size_t kConfigSize = 0x400;  // the last word is the sum of all the others

constexpr uint32_t kMailboxMagic = 0x57635466;  // "WcTf"
constexpr uint32_t kMailboxVersion = 4;
constexpr uint32_t kMailboxEntrySize = 0x80;  // the header is one entry long
constexpr uint32_t kMailboxEntries = 0x7F;
constexpr uint32_t kMailboxDataSize = 0x40000;

constexpr uint32_t kFriendListMagic = 0x5763466C;        // "WcFl"
constexpr uint32_t kSecretFriendListMagic = 0x57634673;  // "WcFs"
constexpr uint32_t kFriendListVersion = 2;
constexpr uint32_t kFriends = 100;
constexpr size_t kFriendListSize = 0x360 + kFriends * 0x140;
constexpr size_t kSecretFriendListSize = 0x800 + kFriends * 0x20;

constexpr uint32_t kDownloadListMagic = 0x5763446C;  // "WcDl"
constexpr uint32_t kDownloadListVersion = 1;
constexpr uint16_t kDownloadTasks = 120;
constexpr uint16_t kFirstApplicationTask = 8;  // slots below are reserved for the system
constexpr size_t kDownloadListSize = 0x800 + kDownloadTasks * 0x200;

void put32(std::vector<uint8_t>& data, size_t offset, uint32_t value) {
    for (int i = 0; i < 4; ++i) data[offset + i] = static_cast<uint8_t>(value >> (24 - 8 * i));
}

void put16(std::vector<uint8_t>& data, size_t offset, uint16_t value) {
    data[offset] = static_cast<uint8_t>(value >> 8);
    data[offset + 1] = static_cast<uint8_t>(value);
}

// Writes `data`, zero-extended to `size`, unless the file already exists.
void seed(const fs::path& path, std::vector<uint8_t> data, size_t size) {
    std::error_code error;
    if (fs::exists(path, error)) return;
    data.resize(size, 0);
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    if (!file) throw std::runtime_error("cannot create " + path.string());
}

std::vector<uint8_t> header(size_t size, uint32_t magic, uint32_t version) {
    std::vector<uint8_t> data(size, 0);
    put32(data, 0, magic);
    put32(data, 4, version);
    return data;
}

std::vector<uint8_t> config() {
    std::vector<uint8_t> data = header(kConfigSize, kConfigMagic, kConfigVersion);
    // No Wii number has been generated (creation stage 0); the mail domain is the default one.
    const char domain[] = "@wii.com";
    std::copy(domain, domain + sizeof(domain) - 1, data.begin() + 0x18);
    uint32_t sum = 0;
    for (size_t offset = 0; offset < kConfigSize - 4; offset += 4) {
        sum += static_cast<uint32_t>(data[offset]) << 24 | static_cast<uint32_t>(data[offset + 1]) << 16 |
               static_cast<uint32_t>(data[offset + 2]) << 8 | data[offset + 3];
    }
    put32(data, kConfigSize - 4, sum);
    return data;
}

std::vector<uint8_t> mailbox_control() {
    std::vector<uint8_t> data = header(kMailboxEntrySize, kMailboxMagic, kMailboxVersion);
    put32(data, 12, kMailboxEntries);   // capacity (+8 is the message count)
    put32(data, 36, kMailboxDataSize);  // free bytes in the message file
    return data;
}

std::vector<uint8_t> download_list() {
    std::vector<uint8_t> data = header(0x80, kDownloadListMagic, kDownloadListVersion);
    put16(data, 18, kFirstApplicationTask);
    put16(data, 20, kDownloadTasks);
    return data;  // the slot table at 0x80 and the task records at 0x800 start empty
}

}  // namespace

void seed_wc24_files(const fs::path& nand_root) {
    const fs::path wc24 = nand_root / "shared2" / "wc24";
    const fs::path mbox = wc24 / "mbox";
    std::error_code error;
    fs::create_directories(mbox, error);
    if (error) throw std::runtime_error("cannot create NAND directory " + mbox.string() + ": " + error.message());

    seed(wc24 / "nwc24msg.cfg", config(), kConfigSize);
    seed(wc24 / "nwc24msg.cbk", config(), kConfigSize);
    seed(wc24 / "nwc24fl.bin", header(0x360, kFriendListMagic, kFriendListVersion), kFriendListSize);
    seed(wc24 / "nwc24fls.bin", header(0x800, kSecretFriendListMagic, kFriendListVersion), kSecretFriendListSize);
    seed(wc24 / "nwc24dl.bin", download_list(), kDownloadListSize);
    for (const char* box : {"send", "recv"}) {
        const std::string name = std::string("wc24") + box;
        seed(mbox / (name + ".ctl"), mailbox_control(), kMailboxEntrySize * (kMailboxEntries + 1));
        seed(mbox / (name + ".mbx"), {}, kMailboxDataSize);
    }
}

}  // namespace redshell::hle
