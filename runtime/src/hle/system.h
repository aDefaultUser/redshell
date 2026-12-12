#pragma once

// The HLE system: the guest image, the boot environment and every device model,
// reachable from handlers through System::get().

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "gx/fifo.h"
#include "hle/ax_mixer.h"
#include "hle/console.h"
#include "hle/dvd.h"
#include "hle/es.h"
#include "hle/kernel.h"
#include "hle/nand.h"
#include "hle/net.h"
#include "redshell/guest.h"
#include "redshell/input.h"
#include "redshell/loader.h"
#include "redshell/memory.h"
#include "redshell/riivolution.h"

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
    // Player N's controller (GameCube port N, Wii Remote channel N), updated every retrace.
    std::array<InputState, kMaxPlayers> host;
    uint32_t players = 1;  // players 0 to players - 1 have controllers connected
    ControllerMode mode = ControllerMode::GameCube;
    bool gamecube(uint32_t port) const { return port < players && mode != ControllerMode::WiiRemote; }
    bool wiimote(uint32_t chan) const { return chan < players && mode != ControllerMode::GameCube; }
    // A Wii Remote's buttons at the latest retrace KPAD/WPAD read it in and the one
    // before, so every read within one retrace reports the same edges.
    struct WiimoteLatch {
        uint32_t read_retrace = UINT32_MAX;
        uint16_t previous = 0;
        uint16_t current = 0;
    };
    std::array<WiimoteLatch, kMaxPlayers> latch;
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

// Totals over the frames the AX DSP model has mixed.
struct AudioStats {
    uint64_t mixed_frames = 0;
    uint64_t voice_frames = 0;  // running voices summed over frames
    uint32_t max_voices = 0;    // most voices running in one frame
    uint64_t started_voices = 0;  // voices found running that were not after the previous frame
    uint64_t ended_voices = 0;    // voices that stopped at the end of their data
    int32_t peak = 0;           // largest absolute sample the AI played
    double sum_squares = 0;     // over every played sample, both channels
    uint64_t samples = 0;       // played samples, both channels
};

// Receives each audio frame the AI plays: interleaved stereo 16-bit samples at 32 kHz.
using AudioSink = std::function<void(std::span<const int16_t> stereo)>;

struct AudioState {
    std::array<RemoteSpeaker, kAxRemoteChannels> speakers;
    uint8_t speaker_volume = 64;
    uint32_t ai_callback = 0;  // AI DMA interrupt handler (the AX output stage)
    uint32_t dsp_task = 0;     // the AX task added to the DSP
    bool awaiting_command_list = false;
    bool frame_submitted = false;  // a command list is waiting for the DSP
    uint32_t command_list = 0;     // the last command list mailed to the DSP
    uint32_t dma_start = 0;        // the block AIInitDMA queued for the AI to play
    uint32_t dma_length = 0;       // in bytes, a multiple of 32
    uint64_t frames = 0;           // AI DMA interrupts (3 ms audio frames)
    Kernel::EventId event = 0;
    bool reported_missing_output = false;  // logged once: a command list without output
    bool reported_long_block = false;      // logged once: a block longer than one frame
    AudioStats stats;
    std::vector<bool> running;  // per voice: running after the last mixed frame
    AudioSink sink;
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
        // A Riivolution XML whose selected options patch the disc's files; its paths are
        // relative to `riivolution_root` (default: the parent of the XML's directory).
        std::optional<std::filesystem::path> riivolution;
        std::optional<std::filesystem::path> riivolution_root;
        std::vector<RiivolutionChoice> riivolution_choices;
        // The disc as the guest sees it: its FST (empty: sys/fst.bin) and the host files
        // that replace or add entries. tools::Session fills these from `riivolution`.
        std::vector<uint8_t> fst;
        std::vector<std::pair<std::string, std::filesystem::path>> disc_files;
        std::filesystem::path nand_dir;
        // A BootMii/Dolphin keys.bin: the console key /dev/es signs with (online play).
        std::optional<std::filesystem::path> keys_bin;
        bool trace = false;
        ControllerMode controllers = ControllerMode::GameCube;
        uint32_t players = 1;  // local players with controllers, 1 to kMaxPlayers
        // System settings (SC): EuRGB60 (60 Hz) and progressive output on PAL consoles,
        // and a 16:9 television.
        bool pal60 = false;
        bool widescreen = false;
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
    const ConsoleIdentity& identity() const { return identity_; }
    const Es& es() const { return es_; }
    Net& net() { return *net_; }
    // The console's Wii number (NWC24 user ID), registered in the WiiConnect24 configuration.
    uint64_t wii_number() const { return wii_number_; }
    // Whether __RedShellKamekInit has placed the Kamek module.
    bool& kamek_loaded() { return kamek_loaded_; }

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
#if defined(__MINGW32__) && !defined(__clang__)
    void log(const char* format, ...) __attribute__((format(gnu_printf, 2, 3)));
#else
    void log(const char* format, ...) __attribute__((format(printf, 2, 3)));
#endif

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
    ConsoleIdentity identity_;
    Es es_;
    uint64_t wii_number_ = 0;
    bool kamek_loaded_ = false;
    std::vector<Milestone> milestones_;
    std::vector<std::string> reports_;
    std::vector<std::string> logged_;
    std::string report_line_;
    std::unique_ptr<Net> net_;  // last: its requests may still refer to the rest
};

}  // namespace redshell::hle
