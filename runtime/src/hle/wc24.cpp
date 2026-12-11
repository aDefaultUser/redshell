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
// Fields NWC24GetMyUserId and NWC24GetIdCreationStage read.
constexpr size_t kConfigUserId = 0x08;      // u64
constexpr size_t kConfigIdCounter = 0x10;   // u32: Wii numbers generated so far
constexpr size_t kConfigIdStage = 0x14;     // u32
constexpr size_t kConfigChecksum = kConfigSize - 4;

constexpr uint8_t kModelRvl = 1;
constexpr uint8_t kAreaEurope = 2;
constexpr uint64_t kUserIdBits = (uint64_t{1} << 53) - 1;
constexpr uint64_t kUserIdCrcPolynomial = 0x635;
// KD's byte substitution and permutation of the scrambled Wii number.
constexpr uint8_t kNibbleTable[16] = {0x4, 0xB, 0x7, 0x9, 0xF, 0x1, 0xD, 0x3, 0xC, 0x2, 0x6, 0xE, 0x8, 0x0, 0xA, 0x5};
constexpr uint8_t kBytePermutation[6] = {0x1, 0x5, 0x0, 0x4, 0x2, 0x3};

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

uint32_t get32(const std::vector<uint8_t>& data, size_t offset) {
    return uint32_t{data[offset]} << 24 | uint32_t{data[offset + 1]} << 16 | uint32_t{data[offset + 2]} << 8 |
           data[offset + 3];
}

void put16(std::vector<uint8_t>& data, size_t offset, uint16_t value) {
    data[offset] = static_cast<uint8_t>(value >> 8);
    data[offset + 1] = static_cast<uint8_t>(value);
}

void write_file(const fs::path& path, const std::vector<uint8_t>& data) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    if (!file) throw std::runtime_error("cannot write " + path.string());
}

// Writes `data`, zero-extended to `size`, unless the file already exists.
void seed(const fs::path& path, std::vector<uint8_t> data, size_t size) {
    std::error_code error;
    if (fs::exists(path, error)) return;
    data.resize(size, 0);
    write_file(path, data);
}

uint8_t byte_at(uint64_t value, int index) { return static_cast<uint8_t>(value >> (8 * index)); }
uint64_t with_byte(uint64_t value, int index, uint8_t byte) {
    return (value & ~(uint64_t{0xFF} << (8 * index))) | (uint64_t{byte} << (8 * index));
}

// Divides the top 43 of 53 bits by the CRC polynomial in place; the remainder is left in
// the low 10 bits.
uint64_t crc_reduce(uint64_t value) {
    for (int bit = 0; bit <= 42; ++bit) {
        if ((value >> (52 - bit)) & 1) value ^= kUserIdCrcPolynomial << (42 - bit);
    }
    return value;
}

std::vector<uint8_t> header(size_t size, uint32_t magic, uint32_t version) {
    std::vector<uint8_t> data(size, 0);
    put32(data, 0, magic);
    put32(data, 4, version);
    return data;
}

uint32_t config_checksum(const std::vector<uint8_t>& data) {
    uint32_t sum = 0;
    for (size_t offset = 0; offset < kConfigChecksum; offset += 4) sum += get32(data, offset);
    return sum;
}

std::vector<uint8_t> config() {
    std::vector<uint8_t> data = header(kConfigSize, kConfigMagic, kConfigVersion);
    // No Wii number yet (creation stage 0); the mail domain is the default one.
    const char domain[] = "@wii.com";
    std::copy(domain, domain + sizeof(domain) - 1, data.begin() + 0x18);
    put32(data, kConfigChecksum, config_checksum(data));
    return data;
}

std::vector<uint8_t> read_config(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    return data;
}

// Gives the configuration a registered Wii number, keeping a valid one it has; true if
// it changed.
bool register_user_id(std::vector<uint8_t>& data, uint32_t device_id) {
    const uint64_t current = uint64_t{get32(data, kConfigUserId)} << 32 | get32(data, kConfigUserId + 4);
    uint64_t user_id = current;
    uint32_t counter = get32(data, kConfigIdCounter);
    if (current == 0 || !valid_nwc24_user_id(current)) {
        std::optional<uint64_t> made;
        while (!made) made = make_nwc24_user_id(device_id, static_cast<uint16_t>(counter++ & 0x1F), kModelRvl, kAreaEurope);
        user_id = *made;
    }
    if (user_id == current && get32(data, kConfigIdStage) == kNwc24StageRegistered) return false;
    put32(data, kConfigUserId, static_cast<uint32_t>(user_id >> 32));
    put32(data, kConfigUserId + 4, static_cast<uint32_t>(user_id));
    put32(data, kConfigIdCounter, counter);
    put32(data, kConfigIdStage, kNwc24StageRegistered);
    put32(data, kConfigChecksum, config_checksum(data));
    return true;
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

std::optional<uint64_t> make_nwc24_user_id(uint32_t device_id, uint16_t counter, uint8_t model, uint8_t area) {
    const uint64_t fields = uint64_t{area} << 50 | uint64_t{model} << 47 | uint64_t{device_id} << 15 |
                            uint64_t{counter & 0x1Fu} << 10;
    uint64_t id = (fields | crc_reduce(fields)) ^ 0x0000B3B3B3B3B3B3;
    id = (id >> 10) | ((id & 0x3FF) << 43);
    for (int i = 0; i < 6; ++i) {
        const uint8_t byte = byte_at(id, i);
        id = with_byte(id, i, static_cast<uint8_t>(kNibbleTable[byte >> 4] << 4 | kNibbleTable[byte & 0xF]));
    }
    const uint64_t substituted = id;
    for (int i = 0; i < 6; ++i) id = with_byte(id, kBytePermutation[i], byte_at(substituted, i));
    id &= kUserIdBits;
    id = ((id << 1) | (id >> 52)) & kUserIdBits;
    id = (id ^ 0x00005E5E5E5E5E5E) & kUserIdBits;
    if (id > kNwc24MaxUserId) return std::nullopt;
    return id;
}

bool valid_nwc24_user_id(uint64_t user_id) {
    if (user_id > kNwc24MaxUserId) return false;
    uint64_t id = (user_id ^ 0x00005E5E5E5E5E5E) & kUserIdBits;
    id = (id >> 1) | ((id & 1) << 52);
    const uint64_t permuted = id;
    for (int i = 0; i < 6; ++i) id = with_byte(id, i, byte_at(permuted, kBytePermutation[i]));
    uint8_t inverse[16];
    for (uint8_t i = 0; i < 16; ++i) inverse[kNibbleTable[i]] = i;
    for (int i = 0; i < 6; ++i) {
        const uint8_t byte = byte_at(id, i);
        id = with_byte(id, i, static_cast<uint8_t>(inverse[byte >> 4] << 4 | inverse[byte & 0xF]));
    }
    id = ((id << 10) | (id >> 43)) & kUserIdBits;
    id ^= 0x0000B3B3B3B3B3B3;
    return crc_reduce(id) == 0;
}

uint64_t seed_wc24_files(const fs::path& nand_root, uint32_t device_id) {
    const fs::path wc24 = nand_root / "shared2" / "wc24";
    const fs::path mbox = wc24 / "mbox";
    std::error_code error;
    fs::create_directories(mbox, error);
    if (error) throw std::runtime_error("cannot create NAND directory " + mbox.string() + ": " + error.message());

    seed(wc24 / "nwc24msg.cfg", config(), kConfigSize);
    seed(wc24 / "nwc24msg.cbk", config(), kConfigSize);
    // Earlier RedShell NANDs have no Wii number yet (stage 0); the backup copy follows the
    // configuration.
    std::vector<uint8_t> data = read_config(wc24 / "nwc24msg.cfg");
    uint64_t user_id = 0;
    if (data.size() == kConfigSize && get32(data, 0) == kConfigMagic && get32(data, 4) == kConfigVersion) {
        if (register_user_id(data, device_id)) {
            write_file(wc24 / "nwc24msg.cfg", data);
            write_file(wc24 / "nwc24msg.cbk", data);
        }
        user_id = uint64_t{get32(data, kConfigUserId)} << 32 | get32(data, kConfigUserId + 4);
    }
    seed(wc24 / "nwc24fl.bin", header(0x360, kFriendListMagic, kFriendListVersion), kFriendListSize);
    seed(wc24 / "nwc24fls.bin", header(0x800, kSecretFriendListMagic, kFriendListVersion), kSecretFriendListSize);
    seed(wc24 / "nwc24dl.bin", download_list(), kDownloadListSize);
    for (const char* box : {"send", "recv"}) {
        const std::string name = std::string("wc24") + box;
        seed(mbox / (name + ".ctl"), mailbox_control(), kMailboxEntrySize * (kMailboxEntries + 1));
        seed(mbox / (name + ".mbx"), {}, kMailboxDataSize);
    }
    return user_id;
}

}  // namespace redshell::hle
