#pragma once

// The console's identity: the system settings the IPL leaves in low memory (setting.txt:
// region, product code, serial number), the MAC address and the device ID that seeds
// the Wii number. Online services tell consoles apart by these, so they must not change
// between boots: they come from an imported NAND's setting.txt when there is one, and
// otherwise from redshell_identity.txt in the NAND directory, generated on first use.

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <span>
#include <string>

namespace redshell::hle {

struct ConsoleIdentity {
    std::string area = "EUR";
    std::string model = "RVL-001(EUR)";
    std::string code = "LEH";  // product code: the letters of the serial number
    std::string serial;        // SERNO: the digits
    std::string video = "PAL";
    std::string game = "EU";
    std::array<uint8_t, 6> mac{};
    uint32_t device_id = 0;  // stands in for the NG ID when no keys.bin is loaded
    bool from_setting_txt = false;
};

// Where the system menu keeps setting.txt, and where the IPL copies it for SC to read.
inline constexpr const char* kSettingTxtPath = "/title/00000001/00000002/data/setting.txt";
inline constexpr uint32_t kSettingTxtAddress = 0x80003800;
inline constexpr size_t kSettingTxtSize = 0x100;

// The identity of the NAND whose host directory is `nand_root`; creates
// redshell_identity.txt there if it is missing or incomplete.
ConsoleIdentity load_console_identity(const std::filesystem::path& nand_root);

// setting.txt is "KEY=VALUE\r\n" lines encrypted with a rotating XOR key (the cipher is
// its own inverse). Decoding stops at the first NUL.
std::array<uint8_t, kSettingTxtSize> encode_setting_txt(const ConsoleIdentity& identity);
std::map<std::string, std::string> decode_setting_txt(std::span<const uint8_t> encrypted);

}  // namespace redshell::hle
