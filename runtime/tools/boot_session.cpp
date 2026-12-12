#include "boot_session.h"

#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <fstream>
#include <optional>
#include <system_error>
#include <unordered_set>

#include "functions.h"
#include "gx/png.h"
#include "gx/vk_renderer.h"
#include "hle/ax_mixer.h"
#include "hle/diagnostics.h"
#include "hle/modules.h"
#include "redshell/hle.h"
#include "redshell/loader.h"
#include "redshell/riivolution.h"

namespace redshell::tools {
namespace {

using namespace redshell::hle;

// Seconds from 2000-01-01 (the Wii epoch) to now, in time-base ticks.
Ticks wall_clock_ticks() {
    constexpr std::time_t kWiiEpoch = 946684800;
    return static_cast<Ticks>(std::time(nullptr) - kWiiEpoch) * kTicksPerSecond;
}

// keys.bin for /dev/es: --keys-bin, else $REDSHELL_KEYS_BIN, else keys/keys.bin if it exists.
std::optional<std::filesystem::path> find_keys_bin(const std::optional<std::filesystem::path>& requested) {
    if (requested) return requested;
    if (const char* path = std::getenv("REDSHELL_KEYS_BIN"); path != nullptr && *path != '\0') return path;
    std::error_code error;
    if (std::filesystem::is_regular_file("keys/keys.bin", error)) return "keys/keys.bin";
    return std::nullopt;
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

unsigned long long ull(uint64_t value) { return static_cast<unsigned long long>(value); }

}  // namespace

bool parse_screenshot(const std::string& spec, Screenshot* out, std::string* error) {
    const size_t colon = spec.find(':');
    if (colon == std::string::npos || colon == 0 || colon + 1 == spec.size()) {
        *error = "--screenshot needs FRAME:PATH, got \"" + spec + "\"";
        return false;
    }
    errno = 0;
    char* end = nullptr;
    const unsigned long long frame = std::strtoull(spec.c_str(), &end, 10);
    if (end != spec.c_str() + colon || errno != 0 || frame == 0 || frame > UINT32_MAX) {
        *error = "--screenshot frame must be a retrace number of at least 1, got \"" + spec + "\"";
        return false;
    }
    out->frame = static_cast<uint32_t>(frame);
    out->path = spec.substr(colon + 1);
    return true;
}

std::string check_press_players(const std::vector<ScriptedPress>& presses, uint32_t players) {
    for (const ScriptedPress& press : presses) {
        if (press.player >= players) {
            const std::string player = std::to_string(press.player + 1);
            return "--press for player " + player + " needs --players " + player + " or more";
        }
    }
    return {};
}

Session::Session() : mem_(std::make_unique<Memory>()) { mem_->map_hardware_scratch(); }

Session::~Session() = default;

bool Session::load(const System::Options& requested, std::optional<uint32_t> wii_seconds) {
    const GuestLayout& layout = guest::guest_layout();
    guest::register_functions();

    System::Options options = requested;
    options.keys_bin = find_keys_bin(options.keys_bin);
    LoadedImage image;
    BootEnvironment env;
    try {
        if (options.riivolution) {
            const std::filesystem::path sys = options.extracted / "sys";
            std::ifstream file(sys / "fst.bin", std::ios::binary);
            if (!file) throw std::runtime_error("cannot open " + (sys / "fst.bin").string());
            const std::vector<uint8_t> fst{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
            const std::filesystem::path root =
                options.riivolution_root.value_or(default_riivolution_root(*options.riivolution));
            RiivolutionDisc disc = apply_riivolution(*options.riivolution, root, options.riivolution_choices, fst);
            std::printf("[boot] Riivolution %s: %zu files replaced, %zu added (FST %zu -> %zu bytes)\n",
                        options.riivolution->string().c_str(), disc.replaced, disc.added, fst.size(), disc.fst.size());
            for (const std::string& note : disc.notes) std::printf("[boot] Riivolution: %s (skipped)\n", note.c_str());
            options.fst = std::move(disc.fst);
            options.disc_files = std::move(disc.files);
        }
        image = load_guest_image(*mem_, layout, options.extracted / "sys" / "main.dol", options.generated);
        // The guest's FST and the DVD model's are the same bytes.
        env = setup_boot_environment(*mem_, options.extracted / "sys", options.fst, layout.kamek, layout.wwfc);
        // With a Kamek module, its loader writes low memory at the constructor hook.
        if (layout.kamek == nullptr) apply_boot_patches(*mem_, layout);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "error: %s\n", error.what());
        return false;
    }
    std::printf("[boot] %s: entry %08X, %zu DOL sections, %zu REL module(s), FST %08X (%u bytes), arena hi %08X\n",
                env.game_id.c_str(), layout.entry, layout.dol_sections.size(), layout.modules.size(), env.fst_address,
                env.fst_size, env.arena_hi);

    for (auto handlers : {os_thread_handlers(), os_system_handlers(), dvd_handlers(), nand_handlers(), ios_handlers(),
                          vi_handlers(), gx_handlers(), audio_handlers(), input_handlers()}) {
        hle::register_handlers(handlers);
    }
    if (const GuestKamek* kamek = layout.kamek) {
        hle::register_handlers(kamek_handlers());
        std::printf("[boot] Kamek module %s: %08X..%08X + BSS %X, %u constructors, loader at %08X%s\n",
                    kamek->image_file, kamek->base, kamek->base + kamek->code_size, kamek->bss_size,
                    (kamek->ctor_end - kamek->ctor_start) / 4, kamek->ctor_hook,
                    kamek->heap != 0 ? " (allocated from the system heap)" : "");
    }
    if (const GuestWwfc* wwfc = layout.wwfc) {
        std::printf("[boot] Retro WFC payload %s: %08X..%08X, v%u.%u.%u, StaticEntry %08X (verified against the "
                    "server's download at handoff)\n",
                    wwfc->image_file, wwfc->base, wwfc->base + wwfc->size, wwfc->version >> 24,
                    (wwfc->version >> 12) & 0xFFF, wwfc->version & 0xFFF, wwfc->base + wwfc->static_entry_offset);
    }
    const hle::BindReport bound = hle::bind(layout.hle_imports);
    std::printf("[boot] HLE: %zu of %zu imports bound\n", bound.bound, layout.hle_imports.size());
    for (const std::string& name : bound.missing) std::printf("[boot] warning: import %s has no handler\n", name.c_str());
    if (!bound.unused.empty()) {
        std::printf("[boot] note: %zu handlers are not imported by this image (re-lift with --hle?):", bound.unused.size());
        for (const std::string& name : bound.unused) std::printf(" %s", name.c_str());
        std::printf("\n");
    }
    hle::set_trace(options.trace);

    const Ticks start = wii_seconds ? static_cast<Ticks>(*wii_seconds) * kTicksPerSecond : wall_clock_ticks();
    kernel_ = std::make_unique<Kernel>(*mem_, Kernel::Config{env.interrupt_stack_top, env.interrupt_context, start});
    try {
        system_ = std::make_unique<System>(*mem_, layout, std::move(image), env, options);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "error: %s\n", error.what());
        return false;
    }
    const ConsoleIdentity& identity = system_->identity();
    std::printf("[boot] console %s%s (%s), Wii number %016llu, %s\n", identity.code.c_str(), identity.serial.c_str(),
                identity.from_setting_txt ? "setting.txt" : "redshell_identity.txt",
                static_cast<unsigned long long>(system_->wii_number()),
                system_->es().has_keys() ? ("keys.bin " + options.keys_bin->string()).c_str()
                                         : "no keys.bin (online sign-in unavailable)");
    const InputHle& input = system_->input();
    const char* controllers = input.mode == ControllerMode::GameCube    ? "GameCube controller"
                              : input.mode == ControllerMode::WiiRemote ? "Wii Remote"
                                                                        : "GameCube controller and Wii Remote";
    std::printf("[boot] %u player%s, each with a %s\n", input.players, input.players == 1 ? "" : "s", controllers);
    return true;
}

void Session::attach_gpu(gx::Backend* backend) {
    processor_ = std::make_unique<gx::CommandProcessor>(*mem_, backend);
    system_->gx().processor = processor_.get();
    mem_->attach_gather_pipe(&system_->gx().fifo);
}

int Session::run(uint32_t frames, unsigned watchdog_seconds) {
    system_->vi().stop_after = frames;
    install_diagnostics(*mem_);
    start_watchdog(*kernel_, watchdog_seconds);
    struct WatchdogGuard {
        ~WatchdogGuard() { stop_watchdog(); }
    } guard;
    int status = 0;
    try {
        kernel_->boot(guest::guest_layout().entry);
        kernel_->run();
    } catch (const GuestFault& fault) {
        kernel_->stop(std::string("guest fault: ") + fault.what(), true);
        status = 3;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "\n[fault] %s\n", error.what());
        print_guest_state(stderr);
        kernel_->stop(std::string("runtime error: ") + error.what(), true);
        status = 3;
    }
    if (status == 0 && (kernel_->failed() || (frames != 0 && system_->vi().retraces < frames))) status = 1;
    return status;
}

void Session::print_summary(double host_seconds, const gx::VkRenderer* renderer) {
    System& system = *system_;
    Kernel& kernel = *kernel_;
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
                    thread->priority, state_name(thread->state), ull(thread->switches), entry ? entry : "?");
        if (thread->state == ThreadState::Waiting) std::printf(" (waiting on %s)", wait_name(thread->waiting_on).c_str());
        std::printf("\n");
    }

    const Dvd::Stats& dvd = system.dvd().stats();
    std::printf("DVD (Vfs): %zu files opened, %llu reads, %.2f MiB\n", dvd.opened.size(), ull(dvd.reads),
                static_cast<double>(dvd.bytes) / (1 << 20));
    print_list("files", dvd.opened, 40);

    const Nand::Stats& nand = system.nand().stats();
    std::printf("NAND (%s): %llu bytes read, %llu bytes written\n", system.options().nand_dir.string().c_str(),
                ull(nand.bytes_read), ull(nand.bytes_written));
    print_list("created", nand.created, 10);
    print_list("opened", nand.opened, 10);

    const ViState& vi = system.vi();
    std::printf("VI: %u retraces (%s), %u frame buffer flips, %llu VIFlush calls\n", vi.retraces,
                vi.tv_format == 1 ? "PAL 50 Hz" : "60 Hz", vi.framebuffer_changes, ull(vi.flushes));
    const GxState& gx = system.gx();
    std::printf("GX: %llu GXCopyDisp, %llu GXCopyTex, %llu GXDrawDone, %llu GXSetDrawDone, %llu draw syncs, "
                "%llu GXBegin draws, %llu display lists\n",
                ull(gx.copy_disp), ull(gx.copy_tex), ull(gx.draw_done), ull(gx.set_draw_done), ull(gx.draw_syncs),
                ull(gx.begins), ull(gx.display_lists));
    if (processor_) {
        const gx::CommandProcessor::Stats& cp = processor_->stats();
        std::printf("GX FIFO: %llu commands, %llu primitives (%llu vertices), %llu display lists, %llu CP / %llu XF "
                    "(+%llu indexed) / %llu BP loads, %llu TLUT loads, %llu EFB copies, %llu unknown opcodes",
                    ull(cp.commands), ull(cp.draws), ull(cp.vertices), ull(cp.display_lists), ull(cp.cp_loads),
                    ull(cp.xf_loads), ull(cp.indexed_xf_loads), ull(cp.bp_loads), ull(cp.tlut_loads), ull(cp.copies),
                    ull(cp.unknown_opcodes));
        if (cp.unknown_opcodes) std::printf(" (last 0x%02X)", cp.last_unknown_opcode);
        std::printf("\n");
    }
    if (renderer) {
        const gx::VkRenderer::Stats& r = renderer->stats();
        std::printf("Vulkan: %llu draws (%llu triangles, %llu skipped), %llu pipelines, %llu submits, %llu display "
                    "copies, %llu EFB->texture copies (%llu sampled, %llu read back), %llu EFB format changes\n",
                    ull(r.draws), ull(r.triangles), ull(r.skipped_draws), ull(r.pipelines), ull(r.submits),
                    ull(r.display_copies), ull(r.efb_copies), ull(r.efb_copy_samples), ull(r.copy_readbacks),
                    ull(r.format_changes));
        std::printf("Resolution: %ux EFB (%ux%u)", renderer->scale(), renderer->efb_width(), renderer->efb_height());
        if (r.recorded_frames) {
            std::printf("; interpolation: %llu frames recorded (%llu with preserved starts), %llu interpolated "
                        "frames (%llu draws moved)",
                        ull(r.recorded_frames), ull(r.preserved_starts), ull(r.interpolated_frames),
                        ull(r.interpolated_draws));
        }
        std::printf("\n");
        static const char* kFormats[16] = {"I4", "I8", "IA4", "IA8", "RGB565", "RGB5A3", "RGBA8", "?7",
                                           "C4", "C8", "C14X2", "?11", "?12", "?13", "CMPR", "?15"};
        std::printf("Textures: %llu decoded (%.2f MiB RGBA8), %llu cache hits, %zu cached;", ull(r.texture_decodes),
                    static_cast<double>(r.texture_bytes) / (1 << 20), ull(r.texture_hits),
                    renderer->cached_textures());
        for (int f = 0; f < 16; ++f) {
            if (r.texture_formats[f]) std::printf(" %s x%llu", kFormats[f], ull(r.texture_formats[f]));
        }
        std::printf("\n");
    }
    const AudioState& audio = system.audio();
    const AudioStats& sound = audio.stats;
    const double rms = sound.samples ? std::sqrt(sound.sum_squares / static_cast<double>(sound.samples)) : 0.0;
    std::printf("Audio: %llu AI frames, %llu mixed at %u Hz; voices %u max, %.1f average, %llu started, %llu "
                "ended; peak %d, RMS %.1f (%.1f dBFS)\n",
                ull(audio.frames), ull(sound.mixed_frames), kAxSampleRate, sound.max_voices,
                sound.mixed_frames ? static_cast<double>(sound.voice_frames) / static_cast<double>(sound.mixed_frames) : 0.0,
                ull(sound.started_voices), ull(sound.ended_voices), sound.peak, rms, rms > 0 ? 20.0 * std::log10(rms / 32768.0) : -INFINITY);
    std::printf("OSReport: %zu lines\n", system.reports().size());

    std::printf("HLE: %llu calls; most frequent:", ull(hle::total_calls()));
    const auto counts = hle::call_counts();
    for (size_t i = 0; i < counts.size() && i < 12; ++i) {
        std::printf("%s %s x%llu", i ? "," : "", counts[i].name, ull(counts[i].calls));
    }
    std::printf("\n");
}

bool save_screenshot(gx::VkRenderer& renderer, const std::filesystem::path& path, uint32_t retrace) {
    std::vector<uint8_t> rgba;
    std::string error;
    if (!renderer.read_display(rgba, &error) ||
        !gx::write_png(path, renderer.display_width(), renderer.display_height(), rgba, &error)) {
        std::printf("[screenshot] retrace %u: %s\n", retrace, error.c_str());
        return false;
    }
    // Coverage: pixels that are not (nearly) black; distinct colors; average color.
    const size_t pixels = rgba.size() / 4;
    size_t lit = 0;
    uint64_t sum[3] = {};
    std::unordered_set<uint32_t> colors;
    for (size_t i = 0; i < pixels; ++i) {
        const uint8_t* p = &rgba[4 * i];
        if (p[0] > 16 || p[1] > 16 || p[2] > 16) ++lit;
        for (int c = 0; c < 3; ++c) sum[c] += p[c];
        if (colors.size() < 1000000) colors.insert(uint32_t{p[0]} << 16 | uint32_t{p[1]} << 8 | p[2]);
    }
    std::printf("[screenshot] retrace %u: %s (%ux%u), %.1f%% non-black, %zu distinct colors, mean RGB (%.0f, %.0f, "
                "%.0f)\n",
                retrace, path.string().c_str(), renderer.display_width(), renderer.display_height(),
                100.0 * static_cast<double>(lit) / static_cast<double>(pixels), colors.size(),
                static_cast<double>(sum[0]) / pixels, static_cast<double>(sum[1]) / pixels,
                static_cast<double>(sum[2]) / pixels);
    return true;
}

}  // namespace redshell::tools
