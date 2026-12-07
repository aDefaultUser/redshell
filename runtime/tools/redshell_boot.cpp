// Boots a lifted game headlessly: loads the image, prepares the boot environment,
// runs `__start` under the HLE kernel for a number of virtual VI frames and prints
// what happened. With --render the GX command stream is executed by the Vulkan
// renderer offscreen, and --screenshot saves the displayed frame at a retrace.
//
//   redshell_boot --extracted build/extracted --generated build/generated
//                 [--mod-dir DIR] [--nand-dir build/nand] [--frames N] [--trace]
//                 [--render] [--screenshot FRAME:PATH.png]... [--press FIRST-LAST:BUTTON]...
//                 [--controller gc|wiimote|both] [--dump-wav PATH.wav]

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "boot_session.h"
#include "gx/vk_renderer.h"
#include "hle/ax_mixer.h"
#include "redshell/input.h"
#include "redshell/vk_host.h"
#include "redshell/wav.h"

using namespace redshell;
using namespace redshell::hle;

namespace {

struct Arguments {
    System::Options options;
    uint32_t frames = 180;
    unsigned watchdog = 30;
    bool render = false;
    std::vector<tools::Screenshot> screenshots;
    std::vector<ScriptedPress> presses;
    std::filesystem::path wav;  // --dump-wav: the mixed audio as a 32 kHz stereo WAV
};

[[noreturn]] void usage(const std::string& message) {
    std::fprintf(stderr,
                 "%s\nusage: redshell_boot --extracted DIR --generated DIR [--mod-dir DIR] [--nand-dir DIR]\n"
                 "                     [--frames N] [--watchdog SECONDS] [--trace] [--render]\n"
                 "                     [--screenshot FRAME:PATH.png]... [--press FIRST-LAST:BUTTON[+BUTTON]]...\n"
                 "                     [--controller gc|wiimote|both] [--dump-wav PATH.wav]\n",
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
        } else if (flag == "--nand-dir") {
            args.options.nand_dir = value();
        } else if (flag == "--frames") {
            args.frames = parse_count(flag, value(), 1);
        } else if (flag == "--watchdog") {
            args.watchdog = parse_count(flag, value(), 0);
        } else if (flag == "--trace") {
            args.options.trace = true;
        } else if (flag == "--render") {
            args.render = true;
        } else if (flag == "--screenshot") {
            tools::Screenshot shot;
            if (!tools::parse_screenshot(value(), &shot, &error)) usage(error);
            args.screenshots.push_back(shot);
        } else if (flag == "--press") {
            const auto press = parse_press(value(), &error);
            if (!press) usage("--press: " + error);
            args.presses.push_back(*press);
        } else if (flag == "--controller") {
            const auto mode = parse_controller_mode(value());
            if (!mode) usage("--controller must be gc, wiimote or both");
            args.options.controllers = *mode;
        } else if (flag == "--dump-wav") {
            args.wav = value();
        } else {
            usage("unknown option " + flag);
        }
    }
    if (args.options.extracted.empty() || args.options.generated.empty()) usage("--extracted and --generated are required");
    if (!args.screenshots.empty() && !args.render) usage("--screenshot needs --render");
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
    std::unique_ptr<gx::VkRenderer> renderer;
    if (args.render) {
        std::string error;
        if (!host.init({.title = "RedShell", .headless = true}, &error)) {
            std::fprintf(stderr, "error: Vulkan: %s\n", error.c_str());
            return 2;
        }
        renderer = std::make_unique<gx::VkRenderer>(host, session.memory());
        if (!renderer->init(&error)) {
            std::fprintf(stderr, "error: GX renderer: %s\n", error.c_str());
            return 2;
        }
        session.attach_gpu(renderer.get());
        std::printf("[boot] rendering offscreen with Vulkan on %s\n", host.device_name().c_str());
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
        system.input().host.buttons = scripted_buttons(args.presses, retrace);
        for (const tools::Screenshot& shot : args.screenshots) {
            if (shot.frame == retrace && renderer) tools::save_screenshot(*renderer, shot.path, retrace);
        }
    };

    const int status = session.run(args.frames, args.watchdog);
    const double host_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - host_start).count();
    session.print_summary(host_seconds, renderer.get());
    if (wav.is_open()) {
        const uint64_t frames = wav.frames();
        const bool written = wav.close();
        std::printf("WAV: %s, %llu frames (%.2f s at %u Hz, stereo)%s\n", args.wav.c_str(),
                    static_cast<unsigned long long>(frames), static_cast<double>(frames) / kAxSampleRate, kAxSampleRate,
                    written ? "" : " - write failed");
    }
    std::printf("Exit code: %d\n", status);
    std::fflush(stdout);
    // Guest threads still parked on their fibers are not unwound; leave without running destructors.
    std::_Exit(status);
}
