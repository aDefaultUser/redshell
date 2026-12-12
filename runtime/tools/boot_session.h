#pragma once

// What redshell_boot and redshell_play share: loading a lifted image, preparing the
// Wii boot environment, binding the HLE, running the kernel and reporting.

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "gx/fifo.h"
#include "hle/kernel.h"
#include "hle/system.h"
#include "redshell/input.h"
#include "redshell/memory.h"

namespace redshell::gx {
class VkRenderer;
}

namespace redshell::tools {

// "<frame>:<path>" captures of the display at a VI retrace.
struct Screenshot {
    uint32_t frame = 0;
    std::filesystem::path path;
};
bool parse_screenshot(const std::string& spec, Screenshot* out, std::string* error);

// Why `presses` cannot be scripted with `players` players (a press for a player beyond
// them), or empty when they can.
std::string check_press_players(const std::vector<ScriptedPress>& presses, uint32_t players);

class Session {
public:
    Session();
    ~Session();

    // Loads the image and boot environment and binds the HLE; prints errors.
    bool load(const hle::System::Options& options, std::optional<uint32_t> wii_seconds = std::nullopt);
    // Routes the write-gather pipe to a GX command processor driving `backend`.
    void attach_gpu(gx::Backend* backend);

    Memory& memory() { return *mem_; }
    hle::Kernel& kernel() { return *kernel_; }
    hle::System& system() { return *system_; }
    gx::CommandProcessor* processor() { return processor_.get(); }

    // Boots `__start` and runs until the kernel stops; returns 0, 1 (stopped early or
    // failed) or 3 (fault). `frames` is the expected number of retraces (0: any).
    int run(uint32_t frames, unsigned watchdog_seconds);
    void print_summary(double host_seconds, const gx::VkRenderer* renderer);

private:
    std::unique_ptr<Memory> mem_;
    std::unique_ptr<hle::Kernel> kernel_;
    std::unique_ptr<hle::System> system_;
    std::unique_ptr<gx::CommandProcessor> processor_;
};

// Writes the renderer's current display image to `path` and prints pixel statistics.
bool save_screenshot(gx::VkRenderer& renderer, const std::filesystem::path& path, uint32_t retrace);

}  // namespace redshell::tools
