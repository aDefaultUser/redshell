#include "presentation.hpp"

#include <EGL/egl.h>
#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace native {
namespace {

constexpr int width = 608, height = 456;
constexpr Uint64 second = 1'000'000'000;

void check(bool ok) {
    if (!ok) throw std::runtime_error(SDL_GetError());
}

// Every deadline is relative to the same epoch. Rounding a single period and
// then adding it repeatedly drifts against the audio clock in long sessions.
struct Clock {
    Uint64 count, period;

    Uint64 deadline(Uint64 n) const { return n / count * period + ((n % count) * period + count - 1) / count; }
    Uint64 index(Uint64 elapsed) const { return elapsed / period * count + elapsed % period * count / period; }
};

constexpr Clock simulation{60000, 1001 * second};

struct Current {
    EGLenum api = eglQueryAPI();
    EGLDisplay display = eglGetCurrentDisplay();
    EGLContext context = eglGetCurrentContext();
    EGLSurface draw = eglGetCurrentSurface(EGL_DRAW);
    EGLSurface read = eglGetCurrentSurface(EGL_READ);

    // SDL's GL backend caches its own current context. Detach it through
    // SDL before returning control to the caller's independent EGL renderer.
    void restore() const {
        if (SDL_WasInit(SDL_INIT_VIDEO) && SDL_GL_GetCurrentContext())
            check(SDL_GL_MakeCurrent(SDL_GL_GetCurrentWindow(), nullptr));
        if (eglQueryAPI() != api && !eglBindAPI(api)) throw std::runtime_error("Could not restore EGL API");
        if (eglGetCurrentContext() == context && eglGetCurrentSurface(EGL_DRAW) == draw &&
            eglGetCurrentSurface(EGL_READ) == read)
            return;
        const auto target = context == EGL_NO_CONTEXT ? eglGetCurrentDisplay() : display;
        if (!eglMakeCurrent(target, draw, read, context))
            throw std::runtime_error("Could not restore offscreen EGL context");
    }
};

// Software windows can use a GL framebuffer, so preserve the binding for
// every backend. Never span a game callback, which may replace its context.
template <class F>
void withSDL(F operation) {
    const Current caller;
    try {
        operation();
    } catch (...) {
        caller.restore();
        throw;
    }
    caller.restore();
}

struct Video {
    Video() { check(SDL_InitSubSystem(SDL_INIT_VIDEO)); }
    ~Video() { SDL_QuitSubSystem(SDL_INIT_VIDEO); }
};

double displayHz(SDL_Window* window) {
    const auto* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window));
    if (!mode) return 0;
    if (mode->refresh_rate_numerator > 0 && mode->refresh_rate_denominator > 0)
        return double(mode->refresh_rate_numerator) / mode->refresh_rate_denominator;
    return mode->refresh_rate;
}

}  // namespace

struct Presentation::State {
    Video video;
    std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window{nullptr, SDL_DestroyWindow};
    std::unique_ptr<SDL_Renderer, decltype(&SDL_DestroyRenderer)> renderer{nullptr, SDL_DestroyRenderer};
    std::unique_ptr<SDL_Texture, decltype(&SDL_DestroyTexture)> texture{nullptr, SDL_DestroyTexture};
    LiveInput live;
    std::optional<unsigned> cap;

    State(const char* title, std::optional<unsigned> fps) : cap(fps) {
        window.reset(SDL_CreateWindow(title, 1280, 720, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY));
        check(bool(window));
        const char* requested = SDL_GetHint(SDL_HINT_RENDER_DRIVER);
        const bool dummy = std::string_view(SDL_GetCurrentVideoDriver()) == "dummy";
        const char* preferred = dummy ? "software" : "vulkan,opengl,opengles2,software";
        renderer.reset(SDL_CreateRenderer(window.get(), requested && *requested ? requested : preferred));
        check(bool(renderer));
        // Manual pacing keeps the game clock independent of vsync and lets
        // us cap below the panel rate without selecting a swap interval.
        SDL_SetRenderVSync(renderer.get(), 0);
        check(SDL_SetRenderLogicalPresentation(renderer.get(), 1280, 720, SDL_LOGICAL_PRESENTATION_LETTERBOX));
        texture.reset(
            SDL_CreateTexture(renderer.get(), SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, width, height));
        check(bool(texture));
        check(SDL_SetTextureBlendMode(texture.get(), SDL_BLENDMODE_NONE));
        check(SDL_SetTextureScaleMode(texture.get(), SDL_SCALEMODE_LINEAR));
    }

    bool poll() {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED ||
                (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_ESCAPE))
                return false;
            live.event(event);
        }
        return true;
    }

    void present(Pixels pixels) const {
        if (pixels.size() != width * height * 4) throw std::runtime_error("Expected a 608 x 456 RGBA display");
        withSDL([&] {
            check(SDL_UpdateTexture(texture.get(), nullptr, pixels.data(), width * 4));
            check(SDL_RenderTexture(renderer.get(), texture.get(), nullptr, nullptr));
            check(SDL_RenderPresent(renderer.get()));
        });
    }
};

Presentation::Presentation(const char* title, std::optional<unsigned> fps) {
    withSDL([&] { state = std::make_unique<State>(title, fps); });
}

Presentation::~Presentation() {
    try {
        withSDL([&] { state.reset(); });
    } catch (const std::exception& error) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "%s", error.what());
    }
}

PresentationStats Presentation::run(unsigned limit, const Step& step, const Render& render) {
    PresentationStats stats;
    stats.driver = SDL_GetCurrentVideoDriver();
    stats.backend = SDL_GetRendererName(state->renderer.get());
    stats.refresh = displayHz(state->window.get());
    Clock display = simulation;
    if (state->cap) {
        if (*state->cap)
            display = {*state->cap, second};
        else
            display = {Uint64(std::llround((stats.refresh > 0 ? stats.refresh : 60) * 1000)), 1000 * second};
    }
    stats.target = double(display.count) * second / display.period;
    std::vector<std::uint8_t> previous;
    const Uint64 start = SDL_GetTicksNS();
    Uint64 slot = 0;
    bool fresh = false;
    for (;;) {
        const Uint64 now = SDL_GetTicksNS() - start;
        const auto nextTick = simulation.deadline(stats.ticks);
        if (limit && stats.ticks == limit && now >= nextTick) break;
        const auto next = std::min(nextTick, display.deadline(slot));
        if (now < next) {
            SDL_DelayPrecise(next - now);
            continue;
        }
        bool running;
        withSDL([&] { running = state->poll(); });
        if (!running) break;
        if (now >= nextTick) {
            ++stats.ticks;
            if (!step(state->live.tick())) break;
            fresh = true;
        }
        const Uint64 elapsed = SDL_GetTicksNS() - start;
        const Uint64 end = simulation.deadline(stats.ticks);
        if (elapsed < display.deadline(slot)) continue;
        // Catch up with sound and input after a stall. When each game update
        // itself overruns the period, still show the completed frames.
        const bool slowUpdate = elapsed - now >= simulation.deadline(1);
        if (elapsed >= end && (!fresh || (!slowUpdate && stats.ticks != limit))) continue;
        const Uint64 current = display.index(elapsed);
        stats.missed += current - slot;
        slot = current + 1;
        if (SDL_GetWindowFlags(state->window.get()) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN)) {
            ++stats.skipped;
            continue;
        }
        const Uint64 begin = simulation.deadline(stats.ticks - 1);
        const float fraction =
            fresh ? 0.f : std::min(std::nextafter(1.f, 0.f), float(elapsed - begin) / float(end - begin));
        fresh = false;
        const auto pixels = render(fraction);
        if (pixels.empty()) {
            ++stats.skipped;
            continue;
        }
        if (fraction > 0 && std::ranges::equal(previous, pixels)) {
            ++stats.unchanged;
            continue;
        }
        state->present(pixels);
        if (state->cap) previous.assign(pixels.begin(), pixels.end());
        ++stats.submitted;
        if (fraction == 0)
            ++stats.game;
        else
            ++stats.interpolated;
    }
    stats.seconds = double(SDL_GetTicksNS() - start) / second;
    return stats;
}

void PresentationStats::report(std::ostream& out) const {
    std::ostringstream line;
    line << std::fixed << std::setprecision(2) << "[display] " << driver << '/' << backend << " target " << target
         << " Hz, panel " << refresh << " Hz, " << ticks << " game ticks, " << submitted << " presentations (" << game
         << " game, " << interpolated << " interpolated), " << missed << " missed, " << skipped << " skipped, "
         << unchanged << " unchanged extras omitted, " << seconds << " s, " << (seconds ? ticks / seconds : 0.)
         << " ticks/s, " << (seconds ? submitted / seconds : 0.) << " presentations/s\n";
    out << line.str();
}

}  // namespace native
