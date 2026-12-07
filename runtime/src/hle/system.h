#pragma once

// The HLE system: the guest image, the boot environment and every device model,
// reachable from handlers through System::get().

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "gx/fifo.h"
#include "hle/dvd.h"
#include "hle/kernel.h"
#include "hle/nand.h"
#include "redshell/guest.h"
#include "redshell/input.h"
#include "redshell/loader.h"
#include "redshell/memory.h"

namespace redshell::hle {

struct ViState {
    uint32_t retraces = 0;
    uint32_t pre_callback = 0;
    uint32_t post_callback = 0;
    uint32_t next_framebuffer = 0;
    uint32_t current_framebuffer = 0;
    uint32_t framebuffer_changes = 0;
    uint32_t tv_format = 0;
    bool black = true;
    bool initialized = false;
    uint64_t flushes = 0;
    Ticks interval = 0;
    Kernel::EventId retrace_event = 0;  // the periodic retrace, once VIInit started it
    uint32_t stop_after = 0;  // stop the kernel after this many retraces (0: never)
    // Called by the host at the start of every retrace (input, pacing, presentation).
    std::function<void(uint32_t retrace)> host_retrace;
};

struct InputHle {
    InputState host;  // the host's controller, updated every retrace
    ControllerMode mode = ControllerMode::GameCube;
    bool gamecube() const { return mode != ControllerMode::WiiRemote; }
    bool wiimote() const { return mode != ControllerMode::GameCube; }
    // Wii Remote buttons at the latest retrace KPAD/WPAD was read in and the one before,
    // so every read within one retrace reports the same edges.
    uint32_t read_retrace = UINT32_MAX;
    uint16_t previous = 0;
    uint16_t current = 0;
    uint32_t connect_callback[4] = {};
    uint32_t extension_callback[4] = {};
    uint32_t sampling_callback[4] = {};
    uint32_t data_format[4] = {};
    bool dpd_enabled[4] = {};
};

struct GxState {
    uint32_t draw_done_callback = 0;
    uint32_t draw_sync_callback = 0;
    uint32_t breakpoint_callback = 0;
    uint16_t last_token = 0;
    uint64_t copy_disp = 0;
    uint64_t copy_tex = 0;
    uint64_t draw_done = 0;
    uint64_t set_draw_done = 0;
    uint64_t draw_syncs = 0;
    uint64_t begins = 0;
    uint64_t display_lists = 0;
    uint32_t first_copy_disp_retrace = 0;
    // GXBegin runs for every draw: its lifted body is looked up once.
    GuestFunction begin_original = nullptr;
    bool begin_resolved = false;
    // Rendering: the bytes written to the write-gather pipe and the command processor
    // that executes them (both absent when the GPU is not emulated).
    std::vector<uint8_t> fifo;
    gx::CommandProcessor* processor = nullptr;
    // Display lists being recorded (GXBeginDisplayList) collect here instead.
    std::vector<uint8_t> display_list;
    bool recording = false;
};

struct AudioState {
    uint32_t ai_callback = 0;
    uint32_t ax_callback = 0;
    bool ai_running = false;
    uint64_t frames = 0;  // audio frames ticked (AX callbacks)
    Kernel::EventId event = 0;
};

// IOS file descriptors handed to the guest (IOS_Open).
struct IosHandle {
    std::string path;
    int32_t nand_fd = -1;  // >= 0 for NAND files
};

struct IosState {
    std::unordered_map<int32_t, IosHandle> handles;
    int32_t next_handle = 3;
};

class System {
public:
    struct Options {
        std::filesystem::path extracted;
        std::filesystem::path generated;
        std::optional<std::filesystem::path> mod_dir;
        std::filesystem::path nand_dir;
        bool trace = false;
        ControllerMode controllers = ControllerMode::GameCube;
    };

    System(Memory& mem, const GuestLayout& layout, LoadedImage image, const BootEnvironment& env, Options options);
    ~System();
    System(const System&) = delete;
    System& operator=(const System&) = delete;

    static System& get();
    static bool active();

    Memory& memory() { return mem_; }
    const GuestLayout& layout() const { return layout_; }
    const LoadedImage& image() const { return image_; }
    const BootEnvironment& env() const { return env_; }
    const Options& options() const { return options_; }
    Dvd& dvd() { return dvd_; }
    Nand& nand() { return nand_; }
    ViState& vi() { return vi_; }
    GxState& gx() { return gx_; }
    AudioState& audio() { return audio_; }
    IosState& ios() { return ios_; }
    InputHle& input() { return input_; }

    // Records the first time a boot milestone is reached.
    void milestone(const std::string& name);
    struct Milestone {
        std::string name;
        Ticks time;
        uint32_t retrace;
    };
    const std::vector<Milestone>& milestones() const { return milestones_; }

    // Guest OSReport output (also echoed to stdout as it happens).
    void report(const std::string& text);
    const std::vector<std::string>& reports() const { return reports_; }
    // Runtime notices (missing files, unsupported requests), printed once each.
    void log(const char* format, ...) __attribute__((format(printf, 2, 3)));

    // Function symbols of the lifted image.
    uint32_t symbol_address(std::string_view name) const;
    // Name of the function containing `address` and the offset into it, or nullptr.
    const char* symbol_at(uint32_t address, uint32_t* offset = nullptr) const;
    // Calls a lifted function by name; false if the image has no such symbol.
    bool call_symbol(PpcContext& ctx, Memory& mem, std::string_view name);

private:
    Memory& mem_;
    const GuestLayout& layout_;
    LoadedImage image_;
    BootEnvironment env_;
    Options options_;
    Dvd dvd_;
    Nand nand_;
    ViState vi_;
    GxState gx_;
    AudioState audio_;
    IosState ios_;
    InputHle input_;
    std::vector<Milestone> milestones_;
    std::vector<std::string> reports_;
    std::vector<std::string> logged_;
    std::string report_line_;
};

}  // namespace redshell::hle
