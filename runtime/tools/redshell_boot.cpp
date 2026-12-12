// Boots a lifted game headlessly: loads the image, prepares the boot environment,
// runs `__start` under the HLE kernel for a number of virtual VI frames and prints
// what happened. With --render the GX command stream is executed by the Vulkan
// renderer offscreen, and --screenshot saves the displayed frame at a retrace.
// --interpolated-shot saves the frame halfway between the last two the game rendered,
// as redshell_play's frame interpolation shows it. --af, --msaa and --no-copy-filter
// turn on redshell_play's picture enhancements (off here, so frames match the console).
// --efb-readback also writes texture copies to guest memory, for games that read them.
//
//   redshell_boot --extracted build/extracted --generated build/generated
//                 [--mod-dir DIR] [--nand-dir build/nand] [--keys-bin keys/keys.bin]
//                 [--riivolution XML [--riivolution-root DIR] [--riivolution-choice OPTION=CHOICE]...]
//                 [--frames N] [--wii-seconds N] [--trace]
//                 [--render] [--scale 1-4] [--af 1-16] [--msaa 1|2|4] [--no-copy-filter] [--efb-readback]
//                 [--60hz] [--widescreen]
//                 [--screenshot FRAME:PATH.png]... [--interpolated-shot FRAME:PATH.png]...
//                 [--press [P1-4:]FIRST-LAST:BUTTON[+BUTTON]]... [--controller gc|wiimote|both]
//                 [--players 1-4] [--dump-wav PATH.wav]

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "boot_session.h"
#include "gx/vk_renderer.h"
#include "hle/ax_mixer.h"
#include "redshell/input.h"
#include "redshell/riivolution.h"
#include "redshell/vk_host.h"
#include "redshell/wav.h"

#ifdef REDSHELL_WRITE_PROFILE
extern "C" int __llvm_profile_write_file();
#endif

using namespace redshell;
using namespace redshell::hle;

namespace {

struct Arguments {
    System::Options options;
    uint32_t frames = 180;
    std::optional<uint32_t> wii_seconds;
    unsigned watchdog = 30;
    bool render = false;
    uint32_t scale = 1;
    gx::RenderOptions enhancements;
    std::vector<tools::Screenshot> screenshots;
    std::vector<tools::Screenshot> interpolated_shots;  // at alpha 0.5
    std::vector<ScriptedPress> presses;
    std::filesystem::path wav;  // --dump-wav: the mixed audio as a 32 kHz stereo WAV
};

[[noreturn]] void usage(const std::string& message) {
    std::fprintf(
        stderr,
        "%s\nusage: redshell_boot --extracted DIR --generated DIR [--mod-dir DIR] [--nand-dir DIR] [--keys-bin PATH]\n"
        "                     [--riivolution XML [--riivolution-root DIR] [--riivolution-choice OPTION=CHOICE]...]\n"
        "                     [--frames N] [--wii-seconds N] [--watchdog SECONDS] [--trace]\n"
        "                     [--render] [--scale 1-4]\n"
        "                     [--af 1-16] [--msaa 1|2|4] [--no-copy-filter] [--efb-readback]\n"
        "                     [--60hz] [--widescreen] [--screenshot FRAME:PATH.png]...\n"
        "                     [--interpolated-shot FRAME:PATH.png]... [--press [P1-4:]FIRST-LAST:BUTTON[+BUTTON]]...\n"
        "                     [--controller gc|wiimote|both] [--players 1-4] [--dump-wav PATH.wav]\n",
        message.c_str());
    std::exit(2);
}

// A decimal number in [minimum, UINT32_MAX]; anything else is a usage error.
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
        } else if (flag == "--wii-seconds") {
            args.wii_seconds = parse_count(flag, value(), 0);
        } else if (flag == "--watchdog") {
            args.watchdog = parse_count(flag, value(), 0);
        } else if (flag == "--trace") {
            args.options.trace = true;
        } else if (flag == "--render") {
            args.render = true;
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
        } else if (flag == "--no-copy-filter") {
            args.enhancements.copy_filter = false;
        } else if (flag == "--efb-readback") {
            args.enhancements.copy_readback = true;
        } else if (flag == "--60hz") {
            args.options.pal60 = true;
        } else if (flag == "--widescreen") {
            args.options.widescreen = true;
        } else if (flag == "--screenshot" || flag == "--interpolated-shot") {
            tools::Screenshot shot;
            if (!tools::parse_screenshot(value(), &shot, &error)) usage(error);
            (flag == "--screenshot" ? args.screenshots : args.interpolated_shots).push_back(shot);
        } else if (flag == "--press") {
            const auto press = parse_press(value(), &error);
            if (!press) usage("--press: " + error);
            args.presses.push_back(*press);
        } else if (flag == "--controller") {
            const auto mode = parse_controller_mode(value());
            if (!mode) usage("--controller must be gc, wiimote or both");
            args.options.controllers = *mode;
        } else if (flag == "--players") {
            const auto players = parse_player(value());
            if (!players) usage("--players must be 1 to 4");
            args.options.players = *players + 1;
        } else if (flag == "--dump-wav") {
            args.wav = value();
        } else {
            usage("unknown option " + flag);
        }
    }
    if (args.options.extracted.empty() || args.options.generated.empty()) usage("--extracted and --generated are required");
    if ((!args.screenshots.empty() || !args.interpolated_shots.empty()) && !args.render) {
        usage("--screenshot and --interpolated-shot need --render");
    }
    if (args.enhancements.copy_readback && !args.render) usage("--efb-readback needs --render");
    if (const std::string why = tools::check_press_players(args.presses, args.options.players); !why.empty()) {
        usage(why);
    }
    return args;
}

}  // namespace

int main(int argc, char** argv) {
    const Arguments args = parse(argc, argv);
    const auto host_start = std::chrono::steady_clock::now();
    std::setvbuf(stdout, nullptr, _IOLBF, 0);

    tools::Session session;
    if (!session.load(args.options, args.wii_seconds)) return 2;

    VkHost host;
    std::unique_ptr<gx::VkRenderer> renderer;
    if (args.render) {
        std::string error;
        if (!host.init({.title = "RedShell", .headless = true}, &error)) {
            std::fprintf(stderr, "error: Vulkan: %s\n", error.c_str());
            return 2;
        }
        renderer = std::make_unique<gx::VkRenderer>(host, session.memory(), args.scale, args.enhancements);
        if (!renderer->init(&error)) {
            std::fprintf(stderr, "error: GX renderer: %s\n", error.c_str());
            return 2;
        }
        renderer->set_interpolation(!args.interpolated_shots.empty());
        session.attach_gpu(renderer.get());
        std::printf("[boot] rendering offscreen with Vulkan on %s at %ux (%ux%u EFB), %ux MSAA, %ux AF\n",
                    host.device_name().c_str(), renderer->scale(), renderer->efb_width(), renderer->efb_height(),
                    renderer->msaa(), renderer->anisotropy());
    }

    System& system = session.system();
    WavWriter wav;
    if (!args.wav.empty()) {
        std::string error;
        if (!wav.open(args.wav, kAxSampleRate, 2, &error)) {
            std::fprintf(stderr, "error: --dump-wav: %s\n", error.c_str());
            return 2;
        }
        system.audio().sink = [&wav](std::span<const int16_t> stereo) { wav.write(stereo); };
    }
    system.vi().host_retrace = [&](uint32_t retrace) {
        for (uint32_t player = 0; player < args.options.players; ++player) {
            system.input().host[player] = scripted_state(args.presses, retrace, player);
        }
        for (const tools::Screenshot& shot : args.screenshots) {
            if (shot.frame == retrace && renderer) tools::save_screenshot(*renderer, shot.path, retrace);
        }
        for (const tools::Screenshot& shot : args.interpolated_shots) {
            if (shot.frame != retrace || !renderer) continue;
            const uint64_t moved = renderer->stats().interpolated_draws;
            if (renderer->render_interpolated(0.5f) == gx::VkRenderer::Interpolated::None) {
                std::printf("[screenshot] retrace %u: no recorded frame to interpolate\n", retrace);
                continue;
            }
            std::printf("[screenshot] retrace %u: interpolated at 0.5, %llu draws moved\n", retrace,
                        static_cast<unsigned long long>(renderer->stats().interpolated_draws - moved));
            tools::save_screenshot(*renderer, shot.path, retrace);
            renderer->render_interpolated(1.0f);  // back to the frame the game rendered
        }
    };

    const int status = session.run(args.frames, args.watchdog);
    const double host_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - host_start).count();
    session.print_summary(host_seconds, renderer.get());
    if (wav.is_open()) {
        const uint64_t frames = wav.frames();
        const bool written = wav.close();
        std::printf("WAV: %s, %llu frames (%.2f s at %u Hz, stereo)%s\n", args.wav.string().c_str(),
                    static_cast<unsigned long long>(frames), static_cast<double>(frames) / kAxSampleRate, kAxSampleRate,
                    written ? "" : " - write failed");
    }
    std::printf("Exit code: %d\n", status);
    std::fflush(stdout);
#ifdef REDSHELL_WRITE_PROFILE
    // _Exit skips LLVM's normal exit handler.
    if (__llvm_profile_write_file() != 0) std::_Exit(1);
#endif
    // Guest threads still parked on their fibers are not unwound; leave without running destructors.
    std::_Exit(status);
}
