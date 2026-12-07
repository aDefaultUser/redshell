#include "hle/system.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <fstream>
#include <stdexcept>

#include "hle/wc24.h"
#include "redshell/dispatch.h"

namespace redshell::hle {
namespace {

System* g_system = nullptr;

std::vector<uint8_t> read_fst(const std::filesystem::path& sys_dir) {
    std::ifstream file(sys_dir / "fst.bin", std::ios::binary);
    if (!file) throw std::runtime_error("cannot open " + (sys_dir / "fst.bin").string());
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

}  // namespace

System::System(Memory& mem, const GuestLayout& layout, LoadedImage image, const BootEnvironment& env, Options options)
    : mem_(mem),
      layout_(layout),
      image_(std::move(image)),
      env_(env),
      options_(std::move(options)),
      dvd_(Vfs(options_.extracted / "files", options_.mod_dir), read_fst(options_.extracted / "sys")),
      nand_(options_.nand_dir, env.title_id_low) {
    if (g_system != nullptr) throw std::logic_error("only one System may exist at a time");
    seed_wc24_files(options_.nand_dir);
    vi_.tv_format = env.tv_format;
    input_.mode = options_.controllers;
    g_system = this;
}

System::~System() { g_system = nullptr; }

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
