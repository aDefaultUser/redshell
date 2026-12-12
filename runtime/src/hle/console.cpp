#include "hle/console.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <optional>
#include <random>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace redshell::hle {
namespace {

namespace fs = std::filesystem;

constexpr uint32_t kSettingTxtKey = 0x73B5DBFA;

// What a console sold in the disc's region has (Dolphin's Boot_BS2Emu.cpp region settings).
struct RegionSettings {
    const char* area;
    const char* video;
    const char* game;
    const char* code;
    uint8_t language;
};
constexpr RegionSettings kEurope{"EUR", "PAL", "EU", "LEH", kLanguageEnglish};
constexpr RegionSettings kUsa{"USA", "NTSC", "US", "LU", kLanguageEnglish};
constexpr RegionSettings kJapan{"JPN", "NTSC", "JP", "LJH", kLanguageJapanese};
constexpr RegionSettings kKorea{"KOR", "NTSC", "KR", "LKH", kLanguageKorean};

const RegionSettings& region_settings(char region) {
    switch (region) {
        case 'E': return kUsa;
        case 'J': return kJapan;
        case 'K': return kKorea;
        default: return kEurope;
    }
}

// The languages the disc's region offers, as Dolphin limits them: Japanese and Korean
// discs have one; USA English, French and Spanish; PAL English to Dutch.
uint8_t language_for_region(char region, uint8_t language) {
    switch (region) {
        case 'J': return kLanguageJapanese;
        case 'K': return kLanguageKorean;
        case 'E': return language == 1 || language == 3 || language == 4 ? language : kLanguageEnglish;
        default: return language >= 1 && language <= 6 ? language : kLanguageEnglish;
    }
}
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

uint16_t be16(std::span<const uint8_t> bytes, size_t at) { return static_cast<uint16_t>(bytes[at] << 8 | bytes[at + 1]); }

int32_t index_of(std::string_view value, std::initializer_list<std::string_view> names) {
    int32_t index = 0;
    for (const std::string_view name : names) {
        if (value == name) return index;
        ++index;
    }
    return -1;
}

}  // namespace

int32_t product_area(std::string_view area) {
    return index_of(area, {"JPN", "USA", "EUR", "AUS", "BRA", "TWN", "ROC", "KOR", "HKG", "ASI", "LTN", "SAF", "CHN"});
}

int32_t product_game_region(std::string_view game) {
    constexpr std::pair<std::string_view, int32_t> kRegions[] = {{"JP", 0}, {"US", 1}, {"EU", 2}, {"KR", 4}, {"CN", 5}};
    for (const auto& [name, number] : kRegions) {
        if (game == name) return number;
    }
    return -1;
}

// "SCv0", an item count, their offsets, then items: a type (top 3 bits) and name length - 1,
// the name, and the data (Dolphin's SysConf.cpp).
std::optional<uint8_t> sysconf_byte(std::span<const uint8_t> sysconf, std::string_view name) {
    constexpr uint8_t kTypeByte = 3;
    if (sysconf.size() < 6 || std::string_view(reinterpret_cast<const char*>(sysconf.data()), 4) != "SCv0") {
        return std::nullopt;
    }
    const size_t count = be16(sysconf, 4);
    for (size_t i = 0; i < count && 8 + 2 * i <= sysconf.size(); ++i) {
        const size_t at = be16(sysconf, 6 + 2 * i);
        if (at >= sysconf.size()) continue;
        const size_t length = (sysconf[at] & 0x1F) + 1;
        if (at + 1 + length >= sysconf.size() || (sysconf[at] >> 5) != kTypeByte) continue;
        if (std::string_view(reinterpret_cast<const char*>(&sysconf[at + 1]), length) == name) {
            return sysconf[at + 1 + length];
        }
    }
    return std::nullopt;
}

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

ConsoleIdentity load_console_identity(const fs::path& nand_root, char region) {
    const RegionSettings& defaults = region_settings(region);
    ConsoleIdentity identity;
    identity.area = defaults.area;
    identity.model = std::string("RVL-001(") + defaults.area + ")";
    identity.code = defaults.code;
    identity.video = defaults.video;
    identity.game = defaults.game;
    const fs::path identity_path = nand_root / kIdentityFile;
    const auto saved = parse_lines(read_text(identity_path));
    const auto value = [&saved](const char* key) {
        const auto it = saved.find(key);
        return it == saved.end() ? std::string() : it->second;
    };

    std::random_device random;
    bool changed = false;
    // A product code saved for another region's disc stays in the file for that region.
    if (const std::string code = value("CODE"); code.size() >= 2 && code.size() <= 3) {
        if (code[1] == identity.code[1]) identity.code = code;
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
            identity.region_mismatch = identity.game != defaults.game;
        }
    }

    const std::string sysconf = read_text(nand_root / fs::path(kSysconfPath).relative_path());
    const auto language =
        sysconf_byte(std::span(reinterpret_cast<const uint8_t*>(sysconf.data()), sysconf.size()), "IPL.LNG");
    identity.language = language_for_region(region, language.value_or(defaults.language));
    return identity;
}

}  // namespace redshell::hle
