#include "hle/system.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <fstream>
#include <stdexcept>

#include "hle/modules.h"
#include "hle/wc24.h"
#include "redshell/dispatch.h"

namespace redshell::hle {
namespace {

System* g_system = nullptr;

std::vector<uint8_t> read_fst(const System::Options& options) {
    if (!options.fst.empty()) return options.fst;
    const std::filesystem::path path = options.extracted / "sys" / "fst.bin";
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("cannot open " + path.string());
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

std::optional<KeysBin> load_keys(const std::optional<std::filesystem::path>& path) {
    if (!path) return std::nullopt;
    std::string error;
    auto keys = load_keys_bin(*path, &error);
    if (!keys) throw std::runtime_error(error);
    return keys;
}

// Where the IPL leaves the console's Wii number for NWC24GetMyUserId.
constexpr uint32_t kLowNwc24UserId = 0x800031C0;

Vfs make_vfs(const System::Options& options) {
    Vfs vfs(options.extracted / "files", options.mod_dir);
    for (const auto& [guest, host] : options.disc_files) vfs.map_file(guest, host);
    return vfs;
}

}  // namespace

System::System(Memory& mem, const GuestLayout& layout, LoadedImage image, const BootEnvironment& env, Options options)
    : mem_(mem),
      layout_(layout),
      image_(std::move(image)),
      env_(env),
      options_(std::move(options)),
      dvd_(make_vfs(options_), read_fst(options_)),
      nand_(options_.nand_dir, env.title_id_low),
      identity_(load_console_identity(options_.nand_dir, env.game_id.size() > 3 ? env.game_id[3] : 'P')),
      es_(load_keys(options_.keys_bin)) {
    if (g_system != nullptr) throw std::logic_error("only one System may exist at a time");
    if (identity_.region_mismatch) {
        log("the NAND's setting.txt is for a %s console, not %s; keeping its settings", identity_.area.c_str(),
            env.game_id.c_str());
    }
    const int32_t area = product_area(identity_.area);
    // The Wii number carries a three-bit area. Keep the PAL default for unknown settings.
    const uint8_t wc24_area = area >= 0 && area < 8 ? static_cast<uint8_t>(area) : 2;
    const uint32_t device_id = es_.has_keys() ? es_.keys()->ng_id : identity_.device_id;
    wii_number_ = seed_wc24_files(options_.nand_dir, device_id, wc24_area);
    // What the IPL leaves in low memory: setting.txt for SC and the Wii number for NWC24.
    mem_.copy_in(kSettingTxtAddress, encode_setting_txt(identity_));
    mem_.write32(kLowNwc24UserId, static_cast<uint32_t>(wii_number_ >> 32));
    mem_.write32(kLowNwc24UserId + 4, static_cast<uint32_t>(wii_number_));
    net_ = std::make_unique<Net>(mem_, identity_.mac);
    vi_.tv_format = env.tv_format;
    input_.mode = options_.controllers;
    input_.players = std::clamp(options_.players, 1u, kMaxPlayers);
    g_system = this;
    if (layout_.wwfc != nullptr) set_dispatch_fallback(&wwfc_handoff);
}

System::~System() {
    if (layout_.wwfc != nullptr) set_dispatch_fallback(nullptr);
    g_system = nullptr;
}

System& System::get() { return *g_system; }

bool System::active() { return g_system != nullptr; }

void System::milestone(const std::string& name) {
    for (const Milestone& m : milestones_) {
        if (m.name == name) return;
    }
    const Ticks now = Kernel::active() ? Kernel::get().now() : 0;
    milestones_.push_back({name, now, vi_.retraces});
    std::printf("[boot] milestone: %s (retrace %u)\n", name.c_str(), vi_.retraces);
    std::fflush(stdout);
}

void System::report(const std::string& text) {
    // OSReport output arrives in fragments; complete lines are recorded and echoed.
    report_line_ += text;
    size_t newline;
    while ((newline = report_line_.find('\n')) != std::string::npos) {
        std::string line = report_line_.substr(0, newline);
        report_line_.erase(0, newline + 1);
        std::printf("[OSReport] %s\n", line.c_str());
        reports_.push_back(std::move(line));
    }
    std::fflush(stdout);
}

void System::log(const char* format, ...) {
    char text[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    if (std::find(logged_.begin(), logged_.end(), text) != logged_.end()) return;
    logged_.emplace_back(text);
    std::printf("[hle] %s\n", text);
    std::fflush(stdout);
}

uint32_t System::symbol_address(std::string_view name) const {
    for (const GuestSymbol& symbol : layout_.symbols) {
        if (name == symbol.name) return symbol.address;
    }
    return 0;
}

const char* System::symbol_at(uint32_t address, uint32_t* offset) const {
    const auto symbols = layout_.symbols;
    auto it = std::upper_bound(symbols.begin(), symbols.end(), address,
                               [](uint32_t value, const GuestSymbol& symbol) { return value < symbol.address; });
    if (it == symbols.begin()) return nullptr;
    --it;
    if (offset != nullptr) *offset = address - it->address;
    return it->name;
}

bool System::call_symbol(PpcContext& ctx, Memory& mem, std::string_view name) {
    const uint32_t address = symbol_address(name);
    if (address == 0 || find_function(address) == nullptr) return false;
    call_guest(ctx, mem, address);
    return true;
}

}  // namespace redshell::hle
