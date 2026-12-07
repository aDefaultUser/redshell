// Boots a lifted game headlessly: loads the image, prepares the boot environment,
// runs `__start` under the HLE kernel for a number of virtual VI frames and prints
// what happened.
//
//   redshell_boot --extracted build/extracted --generated build/generated
//                 [--mod-dir DIR] [--nand-dir build/nand] [--frames N] [--trace]

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <string>

#include "functions.h"
#include "hle/diagnostics.h"
#include "hle/kernel.h"
#include "hle/modules.h"
#include "hle/system.h"
#include "redshell/hle.h"
#include "redshell/loader.h"

using namespace redshell;
using namespace redshell::hle;

namespace {

struct Arguments {
    System::Options options;
    uint32_t frames = 180;
    unsigned watchdog = 30;
};

[[noreturn]] void usage(const char* message);

// A decimal number in [minimum, UINT32_MAX]; anything else is a usage error.
uint32_t parse_count(const std::string& flag, const char* text, uint32_t minimum) {
    errno = 0;
    char* end = nullptr;
    const unsigned long long value = std::strtoull(text, &end, 10);
    if (text[0] == '\0' || text[0] == '-' || *end != '\0' || errno != 0 || value < minimum || value > UINT32_MAX) {
        usage((flag + " needs a whole number of at least " + std::to_string(minimum) + ", got \"" + text + "\"").c_str());
    }
    return static_cast<uint32_t>(value);
}

[[noreturn]] void usage(const char* message) {
    std::fprintf(stderr,
                 "%s\nusage: redshell_boot --extracted DIR --generated DIR [--mod-dir DIR] [--nand-dir DIR]\n"
                 "                     [--frames N] [--watchdog SECONDS] [--trace]\n",
                 message);
    std::exit(2);
}

Arguments parse(int argc, char** argv) {
    Arguments args;
    args.options.nand_dir = "build/nand";
    for (int i = 1; i < argc; ++i) {
        const std::string flag = argv[i];
        auto value = [&]() -> const char* {
            if (i + 1 >= argc) usage(("missing value for " + flag).c_str());
            return argv[++i];
        };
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
        } else {
            usage(("unknown option " + flag).c_str());
        }
    }
    if (args.options.extracted.empty() || args.options.generated.empty()) usage("--extracted and --generated are required");
    return args;
}

// Seconds from 2000-01-01 (the Wii epoch) to now, in time-base ticks.
Ticks wall_clock_ticks() {
    constexpr std::time_t kWiiEpoch = 946684800;
    return static_cast<Ticks>(std::time(nullptr) - kWiiEpoch) * kTicksPerSecond;
}

const char* state_name(ThreadState state) {
    switch (state) {
        case ThreadState::Ready: return "ready";
        case ThreadState::Running: return "running";
        case ThreadState::Waiting: return "waiting";
        case ThreadState::Moribund: return "exited";
        case ThreadState::Dead: return "dead";
    }
    return "?";
}

std::string wait_name(WaitKey key) {
    char text[48];
    const auto low = static_cast<uint32_t>(key);
    if (key == host_wait_key(0x56490001)) {
        std::snprintf(text, sizeof text, "VI retrace");
    } else if (key > 0xFFFFFFFFu && low >= 0x10000000u && low < 0x20000000u) {
        std::snprintf(text, sizeof text, "sleep timer");
    } else if (key > 0xFFFFFFFFu) {
        std::snprintf(text, sizeof text, "host event %X", low);
    } else {
        std::snprintf(text, sizeof text, "queue %08X", static_cast<uint32_t>(key));
    }
    return text;
}

void print_list(const char* title, const std::vector<std::string>& items, size_t limit) {
    std::printf("  %s (%zu):", title, items.size());
    for (size_t i = 0; i < items.size() && i < limit; ++i) std::printf("%s %s", i ? "," : "", items[i].c_str());
    if (items.size() > limit) std::printf(", ...");
    std::printf("\n");
}

void print_summary(System& system, Kernel& kernel, double host_seconds) {
    const double virtual_seconds =
        static_cast<double>(kernel.now() - kernel.config().start_time) / static_cast<double>(kTicksPerSecond);
    std::printf("\n==== RedShell boot summary ====\n");
    std::printf("Result: %s\n", kernel.stop_reason().c_str());
    std::printf("Time: %.3f s virtual, %.2f s host\n", virtual_seconds, host_seconds);

    std::printf("Milestones:\n");
    for (const System::Milestone& m : system.milestones()) {
        std::printf("  [retrace %4u, %7.3f s] %s\n", m.retrace,
                    static_cast<double>(m.time - kernel.config().start_time) / kTicksPerSecond, m.name.c_str());
    }

    std::printf("Threads (%zu):\n", kernel.threads().size());
    for (const auto& thread : kernel.threads()) {
        const char* entry = system.symbol_at(thread->entry);
        std::printf("  #%-2u OSThread %08X prio %2d %-8s switches %-6llu entry %s", thread->id, thread->guest,
                    thread->priority, state_name(thread->state), static_cast<unsigned long long>(thread->switches),
                    entry ? entry : "?");
        if (thread->state == ThreadState::Waiting) std::printf(" (waiting on %s)", wait_name(thread->waiting_on).c_str());
        std::printf("\n");
    }

    const Dvd::Stats& dvd = system.dvd().stats();
    std::printf("DVD (Vfs): %zu files opened, %llu reads, %.2f MiB\n", dvd.opened.size(),
                static_cast<unsigned long long>(dvd.reads), static_cast<double>(dvd.bytes) / (1 << 20));
    print_list("files", dvd.opened, 40);

    const Nand::Stats& nand = system.nand().stats();
    std::printf("NAND (%s): %llu bytes read, %llu bytes written\n", system.options().nand_dir.c_str(),
                static_cast<unsigned long long>(nand.bytes_read), static_cast<unsigned long long>(nand.bytes_written));
    print_list("created", nand.created, 10);
    print_list("opened", nand.opened, 10);

    const ViState& vi = system.vi();
    std::printf("VI: %u retraces (%s), %u frame buffer flips, %llu VIFlush calls\n", vi.retraces,
                vi.tv_format == 1 ? "PAL 50 Hz" : "60 Hz", vi.framebuffer_changes,
                static_cast<unsigned long long>(vi.flushes));
    const GxState& gx = system.gx();
    std::printf("GX: %llu GXCopyDisp, %llu GXCopyTex, %llu GXDrawDone, %llu GXSetDrawDone, %llu draw syncs, "
                "%llu GXBegin draws, %llu display lists\n",
                static_cast<unsigned long long>(gx.copy_disp), static_cast<unsigned long long>(gx.copy_tex),
                static_cast<unsigned long long>(gx.draw_done), static_cast<unsigned long long>(gx.set_draw_done),
                static_cast<unsigned long long>(gx.draw_syncs), static_cast<unsigned long long>(gx.begins),
                static_cast<unsigned long long>(gx.display_lists));
    std::printf("Audio: %llu AX frames\n", static_cast<unsigned long long>(system.audio().frames));
    std::printf("OSReport: %zu lines\n", system.reports().size());

    std::printf("HLE: %llu calls; most frequent:", static_cast<unsigned long long>(hle::total_calls()));
    const auto counts = hle::call_counts();
    for (size_t i = 0; i < counts.size() && i < 12; ++i) {
        std::printf("%s %s x%llu", i ? "," : "", counts[i].name, static_cast<unsigned long long>(counts[i].calls));
    }
    std::printf("\n");
}

}  // namespace

int main(int argc, char** argv) {
    const Arguments args = parse(argc, argv);
    const auto host_start = std::chrono::steady_clock::now();
    std::setvbuf(stdout, nullptr, _IOLBF, 0);

    Memory mem;
    mem.map_hardware_scratch();
    const GuestLayout& layout = guest::guest_layout();
    guest::register_functions();

    LoadedImage image;
    BootEnvironment env;
    try {
        image = load_guest_image(mem, layout, args.options.extracted / "sys" / "main.dol", args.options.generated);
        env = setup_boot_environment(mem, args.options.extracted / "sys");
    } catch (const std::exception& error) {
        std::fprintf(stderr, "error: %s\n", error.what());
        return 2;
    }
    std::printf("[boot] %s: entry %08X, %zu DOL sections, %zu REL module(s), FST %08X (%u bytes), arena hi %08X\n",
                env.game_id.c_str(), layout.entry, layout.dol_sections.size(), layout.modules.size(), env.fst_address,
                env.fst_size, env.arena_hi);

    for (auto handlers : {os_thread_handlers(), os_system_handlers(), dvd_handlers(), nand_handlers(), ios_handlers(),
                          vi_handlers(), gx_handlers(), audio_handlers(), input_handlers()}) {
        hle::register_handlers(handlers);
    }
    const hle::BindReport bound = hle::bind(layout.hle_imports);
    std::printf("[boot] HLE: %zu of %zu imports bound\n", bound.bound, layout.hle_imports.size());
    for (const std::string& name : bound.missing) std::printf("[boot] warning: import %s has no handler\n", name.c_str());
    if (!bound.unused.empty()) {
        std::printf("[boot] note: %zu handlers are not imported by this image (not lifted with --hle?)\n",
                    bound.unused.size());
    }
    hle::set_trace(args.options.trace);

    Kernel kernel(mem, {env.interrupt_stack_top, env.interrupt_context, wall_clock_ticks()});
    System system(mem, layout, std::move(image), env, args.options);
    system.vi().stop_after = args.frames;

    install_diagnostics(mem);
    start_watchdog(kernel, args.watchdog);
    kernel.boot(layout.entry);
    int status = 0;
    try {
        kernel.run();
    } catch (const GuestFault& fault) {
        kernel.stop(std::string("guest fault: ") + fault.what(), true);
        status = 3;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "\n[fault] %s\n", error.what());
        print_guest_state(stderr);
        kernel.stop(std::string("runtime error: ") + error.what(), true);
        status = 3;
    }
    stop_watchdog();

    const double host_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - host_start).count();
    print_summary(system, kernel, host_seconds);
    if (status == 0 && (kernel.failed() || system.vi().retraces < args.frames)) status = 1;
    std::printf("Exit code: %d\n", status);
    std::fflush(stdout);
    // Guest threads still parked on their fibers are not unwound; leave without running destructors.
    std::_Exit(status);
}
