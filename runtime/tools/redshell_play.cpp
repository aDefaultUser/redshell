// Plays a lifted game in a window: the GX command stream is rendered with Vulkan at a
// multiple of the GX resolution, VI retraces are paced at the TV rate in real time,
// the mixed audio plays through SDL3, the SDL3 keyboard and gamepads drive the
// controllers of up to four local players, and the window title shows the frame rate.
//
// Between two retraces the window shows as many frames as the display takes (or
// --fps N), each interpolating the 3D scene between the game's last two frames, while
// the game itself keeps running at its normal speed: they are presented after each
// retrace and also between the guest's GX commands, within the time its emulation
// leaves (not with --vsync, whose presents wait for the display). Interpolated frames lag the game by one frame, so the
// motion they show always moves forward.
//
// The picture is enhanced by default with 16x anisotropic filtering, 2x MSAA and, above
// 1x, no deflicker blur in the display copy (--af, --msaa and --copy-filter change that).
// --efb-readback writes texture copies to guest memory too, for games that read them.
//
//   redshell_play --extracted build/extracted --generated build/generated
//                 [--nand-dir build/nand] [--keys-bin keys/keys.bin] [--mod-dir DIR]
//                 [--riivolution XML [--riivolution-root DIR] [--riivolution-choice OPTION=CHOICE]...]
//                 [--controller gc|wiimote|both] [--players 1-4] [--keyboard-player 1-4|none]
//                 [--scale 1-4] [--af 1-16] [--msaa 1|2|4] [--copy-filter] [--efb-readback]
//                 [--fps uncapped|native|N] [--no-interpolate]
//                 [--60hz | --50hz] [--widescreen | --4:3]
//                 [--vsync | --tear-free | --allow-tearing | --unlocked]
//                 [--size WxH] [--aspect auto|4:3|16:9] [--frames N] [--measure-from N]
//                 [--press [P1-4:]FIRST-LAST:BUTTON[+BUTTON]]... [--screenshot FRAME:PATH.png]... [--mute]

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "boot_session.h"
#include "gx/vk_renderer.h"
#include "hle/ax_mixer.h"
#include "redshell/frame_pacing.h"
#include "redshell/frame_rate.h"
#include "redshell/input.h"
#include "redshell/riivolution.h"
#include "redshell/sdl_audio.h"
#include "redshell/sdl_input.h"
#include "redshell/vk_host.h"

using namespace redshell;
using namespace redshell::hle;

namespace {

struct Arguments {
    System::Options options;
    uint32_t frames = 0;  // 0: until the window is closed
    uint32_t measure_from = 0;
    bool vsync = false;
    bool tear_free = false;
    bool allow_tearing = false;
    bool unlocked = false;
    uint32_t scale = 3;
    gx::RenderOptions enhancements{.anisotropy = 16, .msaa = 2, .copy_filter = false};
    PresentRate rate;  // --fps, then --no-interpolate and --unlocked applied
    bool no_interpolate = false;
    uint32_t width = 1280, height = 720;
    std::optional<float> aspect;  // default: the console's aspect ratio setting
    std::vector<tools::Screenshot> screenshots;
    std::vector<ScriptedPress> presses;
    std::optional<uint32_t> keyboard_player = 0;  // nullopt: the keyboard drives no one
    bool mute = false;
};

// Audio queued ahead of the device at most; more means the guest is running fast.
constexpr uint32_t kMaxAudioLatencyMs = 120;
// How often the window title's frame rate is refreshed, and how often it is also logged.
constexpr double kTitleInterval = 0.25;
constexpr double kLogInterval = 10.0;
// Seconds of each retrace interval that presenting during emulation leaves the guest
// beyond what its last frame took, for frames that take a little longer.
constexpr double kGuestMargin = 0.002;
// How fast the guest's averaged time per retrace follows the latest one.
constexpr double kGuestSmoothing = 0.125;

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
    std::fprintf(
        stderr,
        "%s\nusage: redshell_play --extracted DIR --generated DIR [--nand-dir DIR] [--keys-bin PATH] [--mod-dir DIR]\n"
        "                     [--riivolution XML [--riivolution-root DIR] [--riivolution-choice OPTION=CHOICE]...]\n"
        "                     [--controller gc|wiimote|both] [--players 1-4] [--keyboard-player 1-4|none]\n"
        "                     [--scale 1-4] [--af 1-16] [--msaa 1|2|4]\n"
        "                     [--copy-filter] [--efb-readback] [--fps uncapped|native|N]\n"
        "                     [--no-interpolate] [--60hz | --50hz] [--widescreen | --4:3]\n"
        "                     [--vsync | --tear-free | --allow-tearing | --unlocked] [--size WxH]\n"
        "                     [--aspect auto|4:3|16:9] [--frames N] [--measure-from N] [--press [P1-4:]FIRST-LAST:BUTTON[+BUTTON]]...\n"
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
        } else if (flag == "--riivolution") {
            args.options.riivolution = value();
        } else if (flag == "--riivolution-root") {
            args.options.riivolution_root = value();
        } else if (flag == "--riivolution-choice") {
            const auto choice = parse_riivolution_choice(value());
            if (!choice) usage("--riivolution-choice needs OPTION=CHOICE");
            args.options.riivolution_choices.push_back(*choice);
        } else if (flag == "--nand-dir") {
            args.options.nand_dir = value();
        } else if (flag == "--keys-bin") {
            args.options.keys_bin = value();
        } else if (flag == "--frames") {
            args.frames = parse_count(flag, value(), 1);
        } else if (flag == "--measure-from") {
            args.measure_from = parse_count(flag, value(), 1);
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
        } else if (flag == "--af") {
            args.enhancements.anisotropy = parse_count(flag, value(), 1);
            if (args.enhancements.anisotropy > 16) usage("--af must be 1 to 16");
        } else if (flag == "--msaa") {
            args.enhancements.msaa = parse_count(flag, value(), 1);
            if (args.enhancements.msaa != 1 && args.enhancements.msaa != 2 && args.enhancements.msaa != 4) {
                usage("--msaa must be 1, 2 or 4");
            }
        } else if (flag == "--copy-filter") {
            args.enhancements.copy_filter = true;
        } else if (flag == "--efb-readback") {
            args.enhancements.copy_readback = true;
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
        } else if (flag == "--players") {
            const auto players = parse_player(value());
            if (!players) usage("--players must be 1 to 4");
            args.options.players = *players + 1;
        } else if (flag == "--keyboard-player") {
            const std::string player = value();
            args.keyboard_player = parse_player(player);
            if (!args.keyboard_player && player != "none") usage("--keyboard-player must be 1 to 4 or none");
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
    if (args.frames && args.measure_from >= args.frames) usage("--measure-from must be earlier than --frames");
    if (args.vsync + args.tear_free + args.allow_tearing + args.unlocked > 1) {
        usage("--vsync, --tear-free, --allow-tearing and --unlocked exclude each other");
    }
    if (args.keyboard_player >= args.options.players) {
        usage("--keyboard-player " + std::to_string(*args.keyboard_player + 1) + " needs --players " +
              std::to_string(*args.keyboard_player + 1) + " or more");
    }
    if (const std::string why = tools::check_press_players(args.presses, args.options.players); !why.empty()) {
        usage(why);
    }
    args.rate = resolve_present_rate(args.rate, args.no_interpolate, args.unlocked);
    // A 16:9 console setting makes games render anamorphic frames for a 16:9 screen.
    if (!args.aspect) args.aspect = args.options.widescreen ? 16.0f / 9.0f : 4.0f / 3.0f;
    return args;
}

// Forwards the guest's GX commands to the renderer, calling `between` before each draw
// and after each copy: frames can then be presented while the guest emulates the next one.
class PresentingBackend final : public gx::Backend {
public:
    PresentingBackend(gx::VkRenderer& renderer, std::function<void()> between)
        : renderer_(renderer), between_(std::move(between)) {}

    void draw(const gx::Registers& regs, const gx::DrawCall& call) override {
        between_();
        renderer_.draw(regs, call);
    }
    void copy(const gx::Registers& regs, uint32_t execute) override {
        renderer_.copy(regs, execute);
        between_();
    }
    void invalidate_textures() override { renderer_.invalidate_textures(); }

private:
    gx::VkRenderer& renderer_;
    std::function<void()> between_;
};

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
    gx::VkRenderer renderer(host, session.memory(), args.scale, args.enhancements);
    if (!renderer.init(&error)) {
        std::fprintf(stderr, "error: GX renderer: %s\n", error.c_str());
        return 2;
    }
    renderer.set_interpolation(args.rate.interpolate);
    SdlInput input(args.options.players, args.keyboard_player);
    input.init();
    std::string frames_shown = "native frames";
    if (args.rate.interpolate) {
        frames_shown =
            args.rate.fps ? "interpolated to " + std::to_string(args.rate.fps) + " FPS" : "interpolated, uncapped";
    }
    // Only PAL discs offer 50 Hz; NTSC discs always run at 60 Hz.
    const bool pal_disc = session.system().env().tv_format == 1;
    if (!pal_disc && !args.options.pal60) std::printf("[play] --50hz is ignored: this disc runs at 60 Hz\n");
    std::printf("[play] %s, %ux%u window, %ux internal resolution (%ux%u EFB), %ux MSAA, %ux AF, copy filter %s, "
                "EFB readback %s, %s, %s present mode, %s; %s %s; close the window to quit\n",
                host.device_name().c_str(), args.width, args.height, renderer.scale(), renderer.efb_width(),
                renderer.efb_height(), renderer.msaa(), renderer.anisotropy(),
                args.enhancements.copy_filter || renderer.scale() == 1 ? "on" : "off",
                args.enhancements.copy_readback ? "on" : "off",
                args.unlocked ? "unlocked" : "paced", present_mode_name(host.present_mode()), frames_shown.c_str(),
                !pal_disc || args.options.pal60 ? "60 Hz" : "50 Hz", args.options.widescreen ? "16:9" : "4:3");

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
    bool hidden = false;  // the last present had no window to go to (minimized)
    // A present between GX commands failed this retrace interval: none until the next retrace.
    bool between_failed = false;
    // The newest frame has nothing left to interpolate (it reached alpha 1, or nothing in it
    // moves): no tries between GX commands until the next frame.
    bool between_idle = false;
    // Presents that wait for the display's vblank would stall the guest between its GX
    // commands: with them, frames are only presented after each retrace.
    const bool present_blocks = host.present_mode() == VK_PRESENT_MODE_FIFO_KHR ||
                                host.present_mode() == VK_PRESENT_MODE_FIFO_RELAXED_KHR;
    // Seconds the last interpolated frame took to render and present. It fades every
    // retrace, so one slow frame (compiling a pipeline, say) does not stop interpolating.
    double replay_cost = 0;
    // Seconds of the current retrace interval spent presenting while the guest runs, and
    // how long the guest itself takes per interval (averaged: it varies a lot from one
    // to the next). Presenting during emulation only uses what the guest leaves of the
    // interval, and nothing while the guest is behind its retraces, so the game keeps its speed.
    double interval_seconds = 0, guest_presenting = 0, guest_seconds = 0;
    bool behind = false;
    Clock::time_point guest_start = Clock::now();

    // Shows the display image; false when nothing reached the window (minimized, or an
    // error, or without `wait` the GPU or swapchain was busy).
    auto present = [&](bool wait) {
        std::string present_error;
        bool skipped = false;
        if (!renderer.present(*args.aspect, &present_error, &skipped, wait)) {
            std::fprintf(stderr, "[play] present failed: %s\n", present_error.c_str());
            return false;
        }
        if (wait) hidden = skipped;  // a busy skip is not a minimized window
        if (skipped) return false;
        ++presents;
        ++total_presents;
        return true;
    };
    // A new game frame is shown from the moment the guest finished drawing it, its motion
    // spread over the retraces since the previous one (not the time between the two: when
    // the guest finishes a frame varies, and the motion's speed would vary with it). After
    // a stall (loading) the newest is shown as is.
    uint64_t retraces = 0, newest_retrace = 0;
    auto note_new_frame = [&] {
        const uint64_t frames = renderer.stats().display_copies;
        if (frames == newest_frame) return;
        const uint64_t elapsed = std::max<uint64_t>(retraces - newest_retrace, 1);
        timeline.add_frame(seconds(Clock::now()), static_cast<double>(elapsed) * interval_seconds,
                           4 * interval_seconds);
        newest_frame = frames;
        newest_retrace = retraces;
        showing_newest = false;
        between_idle = false;
    };
    enum class Shown { Presented, NotRendered, PresentFailed };
    // Renders the frame interpolated for `start` and presents it.
    auto present_interpolated = [&](double start, bool wait) {
        using Interpolated = gx::VkRenderer::Interpolated;
        const float alpha = static_cast<float>(timeline.alpha(start));
        if (renderer.render_interpolated(alpha) != Interpolated::Rendered) return Shown::NotRendered;
        if (!present(wait)) return Shown::PresentFailed;
        if (alpha >= 1.0f) showing_newest = true;
        presented_frame = newest_frame;
        schedule.presented();
        replay_cost = seconds(Clock::now()) - start;
        return Shown::Presented;
    };

    // Called before each GX draw and after each copy: thousands of times per frame, so the
    // cheap checks come first and the GPU fence (a system call) last.
    PresentingBackend backend(renderer, [&] {
        if (!args.rate.interpolate) return;
        note_new_frame();
        if (present_blocks || showing_newest || hidden || between_failed || between_idle || !timeline.interpolating()) {
            return;
        }
        if (behind || guest_presenting + replay_cost > interval_seconds - guest_seconds - kGuestMargin) return;
        const double now = seconds(Clock::now());
        if (schedule.due(now) > now) return;
        // Never wait for the GPU or the swapchain here: the guest would stall with them.
        if (!renderer.replay_finished() || !host.present_ready()) return;
        const Shown shown = present_interpolated(now, false);
        between_failed = shown == Shown::PresentFailed;
        between_idle = shown == Shown::NotRendered;
        guest_presenting += seconds(Clock::now()) - now;
    });
    session.attach_gpu(&backend);

    std::optional<double> measure_start;
    uint64_t start_presents = 0, start_frames = 0;
    system.vi().host_retrace = [&](uint32_t retrace) {
        const Clock::time_point retrace_start = Clock::now();
        const double guest = std::chrono::duration<double>(retrace_start - guest_start).count() - guest_presenting;
        guest_seconds += (guest - guest_seconds) * kGuestSmoothing;
        guest_presenting = 0;
        between_failed = false;
        ++retraces;
        if (args.measure_from && retrace == args.measure_from && !measure_start) {
            measure_start = seconds(retrace_start);
            start_presents = total_presents;
            start_frames = renderer.stats().display_copies;
        }
        if (!host.poll_events([&](const SDL_Event& event) { input.handle_event(event); })) {
            kernel.stop("window closed", false);
            return;  // no frame to show or pace
        }
        for (uint32_t player = 0; player < args.options.players; ++player) {
            system.input().host[player] =
                with_scripted(input.state(player), scripted_state(args.presses, retrace, player));
        }

        for (const tools::Screenshot& shot : args.screenshots) {
            if (shot.frame == retrace) tools::save_screenshot(renderer, shot.path, retrace);
        }
        interval_seconds = static_cast<double>(system.vi().interval) / static_cast<double>(kTicksPerSecond);
        const auto interval =
            std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(interval_seconds));
        note_new_frame();

        if (!args.rate.interpolate) {
            present(true);
        } else {
            // Frames until the next retrace is due, each further along from the game's
            // previous frame to its newest. The newest as the game drew it is shown once
            // instead when there is nothing to interpolate or no time left to.
            const double next_retrace = seconds(deadline + interval);
            replay_cost *= 0.9;
            for (;;) {
                const double now = seconds(Clock::now());
                const double due = std::max(schedule.due(now), now);
                if (due > now && due >= next_retrace) break;  // the next present falls in a later retrace
                // The newest frame as drawn is owed unless a later pose of it can still be
                // interpolated in time (so the window never stays on an intermediate pose).
                const bool need_newest = !showing_newest && (presented_frame != newest_frame || hidden ||
                                                             !timeline.interpolating() || timeline.alpha(due) >= 1.0);
                const bool interpolate =
                    !showing_newest && !hidden && timeline.interpolating() && due + replay_cost < next_retrace;
                if (!interpolate && !need_newest) break;  // nothing new to show in time
                std::this_thread::sleep_until(time_point(due));
                if (interpolate) {
                    const Shown shown = present_interpolated(seconds(Clock::now()), true);
                    if (shown == Shown::Presented) continue;
                    if (shown == Shown::PresentFailed) break;  // minimized or failed: try again at the next retrace
                }
                // Nothing (more) to interpolate, and a skipped present may have left an
                // intermediate pose in the display image: show the newest frame as drawn.
                renderer.render_interpolated(1.0f);
                if (!present(true)) break;  // minimized or failed: try again at the next retrace
                showing_newest = true;
                presented_frame = newest_frame;
                schedule.presented();
            }
        }

        const uint64_t frames = renderer.stats().display_copies;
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
            behind = current > deadline;
            if (current < deadline) {
                std::this_thread::sleep_until(deadline);
            } else if (current - deadline > std::chrono::milliseconds(250)) {
                deadline = current;
            }
            // Idle waits for network answers count real time from this retrace's deadline.
            kernel.anchor_real_time(deadline);
        }
        guest_start = Clock::now();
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
    if (measure_start && host_seconds > *measure_start) {
        const double elapsed = host_seconds - *measure_start;
        const uint64_t shown = total_presents - start_presents;
        const uint64_t drawn = renderer.stats().display_copies - start_frames;
        std::printf("Measured from retrace %u: %llu presents in %.3f s (%.1f FPS), %llu game frames (%.2f FPS)\n",
                    args.measure_from, static_cast<unsigned long long>(shown), elapsed,
                    static_cast<double>(shown) / elapsed, static_cast<unsigned long long>(drawn),
                    static_cast<double>(drawn) / elapsed);
    } else if (args.measure_from) {
        std::fprintf(stderr, "[play] no measurement, retrace %u was not reached\n", args.measure_from);
    }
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
