#include "hle/console.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <optional>
#include <random>
#include <stdexcept>
#include <system_error>

namespace redshell::hle {
namespace {

namespace fs = std::filesystem;

constexpr uint32_t kSettingTxtKey = 0x73B5DBFA;
constexpr const char* kIdentityFile = "redshell_identity.txt";
constexpr std::array<uint8_t, 3> kNintendoOui = {0x00, 0x17, 0xAB};

void crypt(std::span<uint8_t> data) {
    uint32_t key = kSettingTxtKey;
    for (uint8_t& byte : data) {
        byte ^= static_cast<uint8_t>(key);
        key = (key << 1) | (key >> 31);
    }
}

std::map<std::string, std::string> parse_lines(const std::string& text) {
    std::map<std::string, std::string> values;
    size_t start = 0;
    while (start < text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t equals = line.find('=');
        if (!line.empty() && line[0] != '#' && equals != std::string::npos) {
            values[line.substr(0, equals)] = line.substr(equals + 1);
        }
        start = end + 1;
    }
    return values;
}

bool all_digits(const std::string& text) {
    return !text.empty() && text.find_first_not_of("0123456789") == std::string::npos;
}

std::optional<std::array<uint8_t, 6>> parse_mac(const std::string& text) {
    std::array<unsigned, 6> parts{};
    char tail = 0;
    if (std::sscanf(text.c_str(), "%2x:%2x:%2x:%2x:%2x:%2x%c", &parts[0], &parts[1], &parts[2], &parts[3], &parts[4],
                    &parts[5], &tail) != 6) {
        return std::nullopt;
    }
    std::array<uint8_t, 6> mac{};
    for (size_t i = 0; i < 6; ++i) mac[i] = static_cast<uint8_t>(parts[i]);
    if (mac == std::array<uint8_t, 6>{}) return std::nullopt;
    return mac;
}

std::string format_mac(const std::array<uint8_t, 6>& mac) {
    char text[18];
    std::snprintf(text, sizeof(text), "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return text;
}

std::string read_text(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

}  // namespace

std::array<uint8_t, kSettingTxtSize> encode_setting_txt(const ConsoleIdentity& identity) {
    const std::string text = "AREA=" + identity.area + "\r\nMODEL=" + identity.model + "\r\nDVD=0\r\nMPCH=0x7FFE\r\nCODE=" +
                             identity.code + "\r\nSERNO=" + identity.serial + "\r\nVIDEO=" + identity.video +
                             "\r\nGAME=" + identity.game + "\r\n";
    if (text.size() >= kSettingTxtSize) throw std::runtime_error("setting.txt does not fit in 256 bytes");
    std::array<uint8_t, kSettingTxtSize> data{};
    std::copy(text.begin(), text.end(), data.begin());
    crypt(data);
    return data;
}

std::map<std::string, std::string> decode_setting_txt(std::span<const uint8_t> encrypted) {
    std::string text(encrypted.begin(), encrypted.end());
    crypt(std::span(reinterpret_cast<uint8_t*>(text.data()), text.size()));
    text.resize(std::min(text.find('\0'), text.size()));
    return parse_lines(text);
}

ConsoleIdentity load_console_identity(const fs::path& nand_root) {
    ConsoleIdentity identity;
    const fs::path identity_path = nand_root / kIdentityFile;
    const auto saved = parse_lines(read_text(identity_path));
    const auto value = [&saved](const char* key) {
        const auto it = saved.find(key);
        return it == saved.end() ? std::string() : it->second;
    };

    std::random_device random;
    bool changed = false;
    if (const std::string code = value("CODE"); code.size() >= 2 && code.size() <= 3) {
        identity.code = code;
    } else {
        changed = true;
    }
    identity.serial = value("SERNO");
    if (!all_digits(identity.serial) || identity.serial.size() != 9 || identity.serial[0] == '0') {
        identity.serial = std::to_string(100'000'000 + random() % 900'000'000);
        changed = true;
    }
    if (const auto mac = parse_mac(value("MAC")); mac && std::equal(kNintendoOui.begin(), kNintendoOui.end(), mac->begin())) {
        identity.mac = *mac;
    } else {
        const uint32_t bits = random();
        identity.mac = {kNintendoOui[0], kNintendoOui[1], kNintendoOui[2], static_cast<uint8_t>(bits >> 16),
                        static_cast<uint8_t>(bits >> 8), static_cast<uint8_t>(bits)};
        changed = true;
    }
    if (const std::string id = value("DEVICE_ID"); id.size() == 8 && id.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos) {
        identity.device_id = static_cast<uint32_t>(std::stoul(id, nullptr, 16));
    }
    if (identity.device_id == 0) {
        while (identity.device_id == 0) identity.device_id = random();
        changed = true;
    }

    if (changed) {
        std::error_code error;
        fs::create_directories(nand_root, error);
        std::ofstream file(identity_path, std::ios::binary | std::ios::trunc);
        char device_id[9];
        std::snprintf(device_id, sizeof(device_id), "%08x", identity.device_id);
        file << "# RedShell console identity, generated once for this NAND. Online services tell\n"
                "# consoles apart by it: keep this file to keep the same identity.\n"
             << "CODE=" << identity.code << "\nSERNO=" << identity.serial << "\nMAC=" << format_mac(identity.mac)
             << "\nDEVICE_ID=" << device_id << "\n";
        if (!file) throw std::runtime_error("cannot write " + identity_path.string());
    }

    // An imported NAND's settings are the console's own and take precedence.
    const fs::path setting_path = nand_root / fs::path(kSettingTxtPath).relative_path();
    const std::string setting = read_text(setting_path);
    if (setting.size() >= kSettingTxtSize) {
        const auto settings = decode_setting_txt(std::span(reinterpret_cast<const uint8_t*>(setting.data()), kSettingTxtSize));
        const auto take = [&settings](const char* key, std::string* field) {
            const auto it = settings.find(key);
            if (it != settings.end() && !it->second.empty()) *field = it->second;
        };
        const auto code = settings.find("CODE");
        const auto serial = settings.find("SERNO");
        if (code != settings.end() && serial != settings.end() && all_digits(serial->second)) {
            take("AREA", &identity.area);
            take("MODEL", &identity.model);
            take("CODE", &identity.code);
            take("SERNO", &identity.serial);
            take("VIDEO", &identity.video);
            take("GAME", &identity.game);
            identity.from_setting_txt = true;
        }
    }
    return identity;
}

}  // namespace redshell::hle
