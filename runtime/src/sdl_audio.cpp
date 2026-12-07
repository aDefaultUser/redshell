#include "redshell/sdl_audio.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <climits>

namespace redshell {

SdlAudioOutput::~SdlAudioOutput() { close(); }

bool SdlAudioOutput::open(uint32_t sample_rate, uint32_t max_latency_ms, std::string* error) {
    close();
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        if (error) *error = std::string("SDL audio: ") + SDL_GetError();
        return false;
    }
    const SDL_AudioSpec spec{SDL_AUDIO_S16, 2, static_cast<int>(sample_rate)};
    stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    if (stream_ == nullptr) {
        if (error) *error = std::string("SDL_OpenAudioDeviceStream: ") + SDL_GetError();
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return false;
    }
    const char* name = SDL_GetAudioDeviceName(SDL_GetAudioStreamDevice(stream_));
    device_name_ = name ? name : "default device";
    max_queued_bytes_ = static_cast<int>(std::min<uint64_t>(uint64_t{sample_rate} * max_latency_ms / 1000 * 4, INT_MAX));
    queued_frames_ = dropped_frames_ = 0;
    SDL_ResumeAudioStreamDevice(stream_);  // device streams open paused
    return true;
}

void SdlAudioOutput::push(std::span<const int16_t> stereo) {
    if (stream_ == nullptr) return;
    const uint64_t frames = stereo.size() / 2;
    if (SDL_GetAudioStreamQueued(stream_) > max_queued_bytes_) {
        dropped_frames_ += frames;
        return;
    }
    if (SDL_PutAudioStreamData(stream_, stereo.data(), static_cast<int>(stereo.size_bytes()))) {
        queued_frames_ += frames;
    } else {
        dropped_frames_ += frames;
    }
}

void SdlAudioOutput::close() {
    if (stream_ == nullptr) return;
    SDL_DestroyAudioStream(stream_);  // also closes the device it opened
    stream_ = nullptr;
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

}  // namespace redshell
