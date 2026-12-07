// Plays a lifted game in a window: the GX command stream is rendered with Vulkan at a
// multiple of the GX resolution, VI retraces are paced at the TV rate in real time,
// the mixed audio plays through SDL3, the SDL3 keyboard and gamepad drive the guest's
// controllers, and the window title shows the frame rate.
//
// Between two retraces the window shows as many frames as the display takes (or
// --fps N), each interpolating the 3D scene between the game's last two frames, while
// the game itself keeps running at its normal speed. Interpolated frames lag the game
// by one frame, so the motion they show always moves forward.
//
//   redshell_play --extracted build/extracted --generated build/generated
//                 [--nand-dir build/nand] [--mod-dir DIR] [--controller gc|wiimote|both]
//                 [--scale 1-4] [--fps uncapped|native|N] [--no-interpolate]
//                 [--60hz | --50hz] [--widescreen | --4:3]
//                 [--vsync | --tear-free | --allow-tearing | --unlocked]
//                 [--size WxH] [--aspect auto|4:3|16:9] [--frames N]
//                 [--press FIRST-LAST:BUTTON]... [--screenshot FRAME:PATH.png]... [--mute]

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <optional>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "boot_session.h"
#include "gx/vk_renderer.h"
#include "hle/ax_mixer.h"
#include "redshell/frame_pacing.h"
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
    bool tear_free = false;
    bool allow_tearing = false;
    bool unlocked = false;
    uint32_t scale = 3;
    PresentRate rate;  // --fps, then --no-interpolate and --unlocked applied
    bool no_interpolate = false;
    uint32_t width = 1280, height = 720;
    std::optional<float> aspect;  // default: the console's aspect ratio setting
    std::vector<tools::Screenshot> screenshots;
    std::vector<ScriptedPress> presses;
    bool mute = false;
};

// Audio queued ahead of the device at most; more means the guest is running fast.
constexpr uint32_t kMaxAudioLatencyMs = 120;
// How often the window title's frame rate is refreshed, and how often it is also logged.
constexpr double kTitleInterval = 0.25;
constexpr double kLogInterval = 10.0;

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
                 "                     [--controller gc|wiimote|both] [--scale 1-4] [--fps uncapped|native|N]\n"
                 "                     [--no-interpolate] [--60hz | --50hz] [--widescreen | --4:3]\n"
                 "                     [--vsync | --tear-free | --allow-tearing | --unlocked] [--size WxH]\n"
                 "                     [--aspect auto|4:3|16:9] [--frames N] [--press FIRST-LAST:BUTTON]...\n"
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
    args.options.pal60 = true;
    args.options.widescreen = true;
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
        } else if (flag == "--tear-free") {
            args.tear_free = true;
        } else if (flag == "--allow-tearing") {
            args.allow_tearing = true;
        } else if (flag == "--unlocked") {
            args.unlocked = true;
        } else if (flag == "--scale") {
            args.scale = parse_count(flag, value(), 1);
            if (args.scale > 4) usage("--scale must be 1 to 4");
        } else if (flag == "--fps") {
            const std::string fps = value();
            const auto rate = parse_fps(fps);
            if (!rate) usage("--fps must be uncapped, native or a whole number of at least 1, got \"" + fps + "\"");
            args.rate = *rate;
        } else if (flag == "--no-interpolate") {
            args.no_interpolate = true;
        } else if (flag == "--60hz") {
            args.options.pal60 = true;
        } else if (flag == "--50hz") {
            args.options.pal60 = false;
        } else if (flag == "--widescreen") {
            args.options.widescreen = true;
        } else if (flag == "--4:3") {
            args.options.widescreen = false;
        } else if (flag == "--size") {
            const std::string size = value();
            unsigned w = 0, h = 0;
            if (std::sscanf(size.c_str(), "%ux%u", &w, &h) != 2 || w < 64 || h < 64) usage("--size needs WxH");
            args.width = w, args.height = h;
        } else if (flag == "--aspect") {
            const std::string aspect = value();
            if (aspect == "4:3") args.aspect = 4.0f / 3.0f;
            else if (aspect == "16:9") args.aspect = 16.0f / 9.0f;
            else if (aspect == "auto") args.aspect.reset();
            else usage("--aspect must be auto, 4:3 or 16:9");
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
    if (args.vsync + args.tear_free + args.allow_tearing + args.unlocked > 1) {
        usage("--vsync, --tear-free, --allow-tearing and --unlocked exclude each other");
    }
    args.rate = resolve_present_rate(args.rate, args.no_interpolate, args.unlocked);
    // A 16:9 console setting makes games render anamorphic frames for a 16:9 screen.
    if (!args.aspect) args.aspect = args.options.widescreen ? 16.0f / 9.0f : 4.0f / 3.0f;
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
    // Mailbox by default: uncapped like immediate, but a frame never shows half of the next.
    const PresentMode present_mode = args.vsync           ? PresentMode::Fifo
                                     : args.allow_tearing ? PresentMode::Immediate
                                                          : PresentMode::Mailbox;
    const VkHostConfig config{
        .title = "RedShell", .width = args.width, .height = args.height, .present_mode = present_mode};
    if (!host.init(config, &error)) {
        std::fprintf(stderr, "error: cannot open the Vulkan window: %s\n", error.c_str());
        return 2;
    }
    gx::VkRenderer renderer(host, session.memory(), args.scale);
    if (!renderer.init(&error)) {
        std::fprintf(stderr, "error: GX renderer: %s\n", error.c_str());
        return 2;
    }
    renderer.set_interpolation(args.rate.interpolate);
    session.attach_gpu(&renderer);
    SdlInput input;
    input.init();
    std::string frames_shown = "native frames";
    if (args.rate.interpolate) {
        frames_shown =
            args.rate.fps ? "interpolated to " + std::to_string(args.rate.fps) + " FPS" : "interpolated, uncapped";
    }
    std::printf("[play] %s, %ux%u window, %ux internal resolution (%ux%u EFB), %s, %s present mode, %s; "
                "%s %s; close the window to quit\n",
                host.device_name().c_str(), args.width, args.height, renderer.scale(), renderer.efb_width(),
                renderer.efb_height(), args.unlocked ? "unlocked" : "paced", present_mode_name(host.present_mode()),
                frames_shown.c_str(), args.options.pal60 ? "60 Hz" : "50 Hz",
                args.options.widescreen ? "16:9" : "4:3");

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
    // Host time in seconds since the start, and back.
    auto seconds = [&](Clock::time_point t) { return std::chrono::duration<double>(t - host_start).count(); };
    auto time_point = [&](double s) {
        return host_start + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(s));
    };
    Clock::time_point deadline = Clock::now();
    const std::string game = game_title(args.options.extracted);
    RateMeter present_rate, game_rate, retrace_rate;
    uint64_t shown_frames = 0, presents = 0, total_presents = 0;
    double next_title = 0, next_log = kLogInterval;
    uint64_t newest_frame = 0, presented_frame = 0;
    FrameTimeline timeline;
    PresentSchedule schedule(args.rate.fps);
    // The newest game frame was presented as drawn: interpolated frames would step back
    // until the next one arrives.
    bool showing_newest = false;
    bool hidden = false;     // the last present had no window to go to (minimized)
    // Seconds the last interpolated frame took to render and present. It fades every
    // retrace, so one slow frame (compiling a pipeline, say) does not stop interpolating.
    double replay_cost = 0;

    // Shows the display image; false when nothing reached the window (minimized, or an error).
    auto present = [&] {
        std::string present_error;
        bool skipped = false;
        if (!renderer.present(*args.aspect, &present_error, &skipped)) {
            std::fprintf(stderr, "[play] present failed: %s\n", present_error.c_str());
            return false;
        }
        hidden = skipped;
        if (skipped) return false;
        ++presents;
        ++total_presents;
        return true;
    };

    system.vi().host_retrace = [&](uint32_t retrace) {
        if (!host.poll_events([&](const SDL_Event& event) { input.handle_event(event); })) {
            kernel.stop("window closed", false);
            return;  // no frame to show or pace
        }
        InputState state = input.state();
        state.buttons |= scripted_buttons(args.presses, retrace);
        system.input().host = state;

        for (const tools::Screenshot& shot : args.screenshots) {
            if (shot.frame == retrace) tools::save_screenshot(renderer, shot.path, retrace);
        }
        const double interval_seconds =
            static_cast<double>(system.vi().interval) / static_cast<double>(kTicksPerSecond);
        const auto interval =
            std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(interval_seconds));
        const uint64_t frames = renderer.stats().display_copies;
        if (frames != newest_frame) {
            // Frames arrive at a retrace's scheduled time; after a stall (loading) the
            // newest is shown as is.
            timeline.add_frame(seconds(deadline), 4 * interval_seconds);
            newest_frame = frames;
            showing_newest = false;
        }

        if (!args.rate.interpolate) {
            present();
        } else {
            // Frames until the next retrace is due, each further along from the game's
            // previous frame to its newest. The newest as the game drew it is shown once
            // instead when there is nothing to interpolate or no time left to.
            using Interpolated = gx::VkRenderer::Interpolated;
            const double next_retrace = seconds(deadline + interval);
            replay_cost *= 0.9;
            for (;;) {
                const double now = seconds(Clock::now());
                const double due = std::max(schedule.due(now), now);
                if (due > now && due >= next_retrace) break;  // the next present falls in a later retrace
                const bool unseen = presented_frame != newest_frame;
                const bool interpolate =
                    !showing_newest && !hidden && timeline.interpolating() && due + replay_cost < next_retrace;
                if (!interpolate && !unseen) break;  // nothing new to show in time
                std::this_thread::sleep_until(time_point(due));
                const double start = seconds(Clock::now());
                const Interpolated result =
                    interpolate ? renderer.render_interpolated(static_cast<float>(timeline.alpha(start)))
                                : Interpolated::None;
                if (result != Interpolated::Rendered) {
                    if (!unseen) break;
                    showing_newest = true;
                }
                if (!present()) break;  // minimized or failed: try again at the next retrace
                presented_frame = newest_frame;
                schedule.presented();
                if (result == Interpolated::Rendered) replay_cost = seconds(Clock::now()) - start;
            }
        }

        const double now = seconds(Clock::now());
        game_rate.add(now, static_cast<uint32_t>(frames - shown_frames));
        present_rate.add(now, static_cast<uint32_t>(presents));
        presents = 0;
        retrace_rate.add(now);
        shown_frames = frames;
        if (now >= next_title) {
            const Ticks vi_interval = system.vi().interval;
            const double nominal =
                vi_interval ? static_cast<double>(kTicksPerSecond) / static_cast<double>(vi_interval) : 0.0;
            const double retraces = retrace_rate.rate(now);
            const std::string title =
                args.rate.interpolate ? format_title(game, present_rate.rate(now), retraces, nominal, renderer.scale(),
                                                     game_rate.rate(now))
                                      : format_title(game, game_rate.rate(now), retraces, nominal, renderer.scale());
            host.set_title(title);
            next_title = now + kTitleInterval;
            if (now >= next_log) {
                std::printf("[play] %s\n", title.c_str());
                next_log = now + kLogInterval;
            }
        }

        // Real-time pacing at the TV rate; after a long stall, start over instead of racing.
        if (!args.unlocked) {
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
    std::printf("Presented: %llu frames in %.1f s (%.1f FPS on average), %llu game frames\n",
                static_cast<unsigned long long>(total_presents), host_seconds,
                host_seconds > 0 ? static_cast<double>(total_presents) / host_seconds : 0.0,
                static_cast<unsigned long long>(renderer.stats().display_copies));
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
