#pragma once

// Plays the guest's mixed audio on the default SDL3 playback device. Frames are
// queued on an SDL audio stream that converts to the device format; when more than
// `max_latency_ms` is already queued (the guest running ahead of real time) new
// frames are dropped instead of letting latency grow.

#include <cstdint>
#include <span>
#include <string>

struct SDL_AudioStream;

namespace redshell {

class SdlAudioOutput {
public:
    SdlAudioOutput() = default;
    ~SdlAudioOutput();
    SdlAudioOutput(const SdlAudioOutput&) = delete;
    SdlAudioOutput& operator=(const SdlAudioOutput&) = delete;

    bool open(uint32_t sample_rate, uint32_t max_latency_ms, std::string* error);
    // Queues interleaved 16-bit stereo samples.
    void push(std::span<const int16_t> stereo);
    void close();

    bool is_open() const { return stream_ != nullptr; }
    const std::string& device_name() const { return device_name_; }
    uint64_t queued_frames() const { return queued_frames_; }
    uint64_t dropped_frames() const { return dropped_frames_; }

private:
    SDL_AudioStream* stream_ = nullptr;
    std::string device_name_;
    int max_queued_bytes_ = 0;
    uint64_t queued_frames_ = 0;
    uint64_t dropped_frames_ = 0;
};

}  // namespace redshell
