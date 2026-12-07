// Plays a lifted game in a window: the GX command stream is rendered with Vulkan,
// VI retraces are paced at the TV rate in real time, the mixed audio plays through
// SDL3, the SDL3 keyboard and gamepad drive the guest's controllers, and the window
// title shows the frame rate.
//
//   redshell_play --extracted build/extracted --generated build/generated
//                 [--nand-dir build/nand] [--mod-dir DIR] [--controller gc|wiimote|both]
//                 [--vsync | --unlocked] [--size WxH] [--aspect 4:3|16:9] [--frames N]
//                 [--press FIRST-LAST:BUTTON]... [--screenshot FRAME:PATH.png]... [--mute]

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "boot_session.h"
#include "gx/vk_renderer.h"
#include "hle/ax_mixer.h"
#include "redshell/frame_rate.h"
#include "redshell/input.h"
#include "redshell/sdl_audio.h"
#include "redshell/sdl_input.h"
#include "redshell/vk_host.h"

using namespace redshell;
using namespace redshell::hle;

namespace {

struct Arguments {
    System::Options options;
    uint32_t frames = 0;  // 0: until the window is closed
    bool vsync = false;
    bool unlocked = false;
    uint32_t width = 1280, height = 720;
    float aspect = 4.0f / 3.0f;
    std::vector<tools::Screenshot> screenshots;
    std::vector<ScriptedPress> presses;
    bool mute = false;
};

// Audio queued ahead of the device at most; more means the guest is running fast.
constexpr uint32_t kMaxAudioLatencyMs = 120;
// How often the window title's frame rate is refreshed.
constexpr double kTitleInterval = 0.25;

// The game title from the disc header (sys/boot.bin), or empty.
std::string game_title(const std::filesystem::path& extracted) {
    std::ifstream header(extracted / "sys" / "boot.bin", std::ios::binary);
    char name[64] = {};
    if (!header.seekg(0x20).read(name, sizeof name)) return {};
    std::string title(name, strnlen(name, sizeof name));
    while (!title.empty() && title.back() == ' ') title.pop_back();
    return title;
}

[[noreturn]] void usage(const std::string& message) {
    std::fprintf(stderr,
                 "%s\nusage: redshell_play --extracted DIR --generated DIR [--nand-dir DIR] [--mod-dir DIR]\n"
                 "                     [--controller gc|wiimote|both] [--vsync | --unlocked] [--size WxH]\n"
                 "                     [--aspect 4:3|16:9] [--frames N] [--press FIRST-LAST:BUTTON]...\n"
                 "                     [--screenshot FRAME:PATH.png]... [--mute]\n",
                 message.c_str());
    std::exit(2);
}

uint32_t parse_count(const std::string& flag, const char* text, uint32_t minimum) {
    errno = 0;
    char* end = nullptr;
    const unsigned long long value = std::strtoull(text, &end, 10);
    if (text[0] == '\0' || text[0] == '-' || *end != '\0' || errno != 0 || value < minimum || value > UINT32_MAX) {
        usage(flag + " needs a whole number of at least " + std::to_string(minimum) + ", got \"" + text + "\"");
    }
    return static_cast<uint32_t>(value);
}

Arguments parse(int argc, char** argv) {
    Arguments args;
    args.options.nand_dir = "build/nand";
    for (int i = 1; i < argc; ++i) {
        const std::string flag = argv[i];
        auto value = [&]() -> const char* {
            if (i + 1 >= argc) usage("missing value for " + flag);
            return argv[++i];
        };
        std::string error;
        if (flag == "--extracted") {
            args.options.extracted = value();
        } else if (flag == "--generated") {
            args.options.generated = value();
        } else if (flag == "--mod-dir") {
            args.options.mod_dir = value();
        } else if (flag == "--nand-dir") {
            args.options.nand_dir = value();
        } else if (flag == "--frames") {
            args.frames = parse_count(flag, value(), 1);
        } else if (flag == "--vsync") {
            args.vsync = true;
        } else if (flag == "--unlocked") {
            args.unlocked = true;
        } else if (flag == "--size") {
            const std::string size = value();
            unsigned w = 0, h = 0;
            if (std::sscanf(size.c_str(), "%ux%u", &w, &h) != 2 || w < 64 || h < 64) usage("--size needs WxH");
            args.width = w, args.height = h;
        } else if (flag == "--aspect") {
            const std::string aspect = value();
            if (aspect == "4:3") args.aspect = 4.0f / 3.0f;
            else if (aspect == "16:9") args.aspect = 16.0f / 9.0f;
            else usage("--aspect must be 4:3 or 16:9");
        } else if (flag == "--controller") {
            const auto mode = parse_controller_mode(value());
            if (!mode) usage("--controller must be gc, wiimote or both");
            args.options.controllers = *mode;
        } else if (flag == "--press") {
            const auto press = parse_press(value(), &error);
            if (!press) usage("--press: " + error);
            args.presses.push_back(*press);
        } else if (flag == "--screenshot") {
            tools::Screenshot shot;
            if (!tools::parse_screenshot(value(), &shot, &error)) usage(error);
            args.screenshots.push_back(shot);
        } else if (flag == "--mute") {
            args.mute = true;
        } else {
            usage("unknown option " + flag);
        }
    }
    if (args.options.extracted.empty() || args.options.generated.empty()) usage("--extracted and --generated are required");
    if (args.vsync && args.unlocked) usage("--vsync and --unlocked exclude each other");
    return args;
}

}  // namespace

int main(int argc, char** argv) {
    const Arguments args = parse(argc, argv);
    const auto host_start = std::chrono::steady_clock::now();
    std::setvbuf(stdout, nullptr, _IOLBF, 0);

    tools::Session session;
    if (!session.load(args.options)) return 2;

    VkHost host;
    std::string error;
    const VkHostConfig config{.title = "RedShell", .width = args.width, .height = args.height, .vsync = args.vsync};
    if (!host.init(config, &error)) {
        std::fprintf(stderr, "error: cannot open the Vulkan window: %s\n", error.c_str());
        return 2;
    }
    gx::VkRenderer renderer(host, session.memory());
    if (!renderer.init(&error)) {
        std::fprintf(stderr, "error: GX renderer: %s\n", error.c_str());
        return 2;
    }
    session.attach_gpu(&renderer);
    SdlInput input;
    input.init();
    std::printf("[play] %s, %ux%u window, %s; close the window to quit\n", host.device_name().c_str(), args.width,
                args.height, args.unlocked ? "unlocked" : args.vsync ? "paced, vsync" : "paced");

    System& system = session.system();
    Kernel& kernel = session.kernel();
    SdlAudioOutput audio;
    if (args.mute) {
        std::printf("[play] audio muted\n");
    } else if (audio.open(kAxSampleRate, kMaxAudioLatencyMs, &error)) {
        std::printf("[play] audio: %s, %u Hz stereo\n", audio.device_name().c_str(), kAxSampleRate);
        system.audio().sink = [&audio](std::span<const int16_t> stereo) { audio.push(stereo); };
    } else {
        std::fprintf(stderr, "[play] warning: no audio output: %s\n", error.c_str());
    }

    using Clock = std::chrono::steady_clock;
    Clock::time_point deadline = Clock::now();
    const std::string game = game_title(args.options.extracted);
    RateMeter frame_rate, retrace_rate;
    uint64_t shown_frames = 0;
    double next_title = 0;
    system.vi().host_retrace = [&](uint32_t retrace) {
        if (!host.poll_events([&](const SDL_Event& event) { input.handle_event(event); })) {
            kernel.stop("window closed", false);
            return;  // no frame to show or pace
        }
        InputState state = input.state();
        state.buttons |= scripted_buttons(args.presses, retrace);
        system.input().host = state;

        std::string present_error;
        if (!renderer.present(args.aspect, &present_error)) {
            std::fprintf(stderr, "[play] present failed: %s\n", present_error.c_str());
        }
        for (const tools::Screenshot& shot : args.screenshots) {
            if (shot.frame == retrace) tools::save_screenshot(renderer, shot.path, retrace);
        }

        const double now = std::chrono::duration<double>(Clock::now() - host_start).count();
        const uint64_t frames = renderer.stats().display_copies;
        frame_rate.add(now, static_cast<uint32_t>(frames - shown_frames));
        retrace_rate.add(now);
        shown_frames = frames;
        if (now >= next_title) {
            const Ticks interval = system.vi().interval;
            const double nominal = interval ? static_cast<double>(kTicksPerSecond) / static_cast<double>(interval) : 0.0;
            host.set_title(format_title(game, frame_rate.rate(now), retrace_rate.rate(now), nominal));
            next_title = now + kTitleInterval;
        }

        // Real-time pacing at the TV rate; after a long stall, start over instead of racing.
        if (!args.unlocked) {
            const auto interval = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(
                static_cast<double>(system.vi().interval) / static_cast<double>(kTicksPerSecond)));
            deadline += interval;
            const Clock::time_point current = Clock::now();
            if (current < deadline) {
                std::this_thread::sleep_until(deadline);
            } else if (current - deadline > std::chrono::milliseconds(250)) {
                deadline = current;
            }
        }
    };

    // No spin watchdog here: presenting can block for as long as the compositor wants
    // (vsync on a hidden or minimized window), which would look like a guest hang.
    // redshell_boot keeps it for headless runs.
    const int status = session.run(args.frames, 0);
    const double host_seconds = std::chrono::duration<double>(Clock::now() - host_start).count();
    session.print_summary(host_seconds, &renderer);
    if (audio.is_open()) {
        std::printf("Audio output: %llu frames queued, %llu dropped\n",
                    static_cast<unsigned long long>(audio.queued_frames()),
                    static_cast<unsigned long long>(audio.dropped_frames()));
        system.audio().sink = nullptr;
        audio.close();
    }
    std::printf("Exit code: %d\n", status);
    std::fflush(stdout);
    std::_Exit(status);
}
