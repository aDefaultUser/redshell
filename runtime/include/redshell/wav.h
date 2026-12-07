#pragma once

// Writes 16-bit PCM WAV files incrementally: samples append as they are produced and
// close() fills in the header sizes.

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <span>
#include <string>

namespace redshell {

class WavWriter {
public:
    WavWriter() = default;
    ~WavWriter();
    WavWriter(const WavWriter&) = delete;
    WavWriter& operator=(const WavWriter&) = delete;

    bool open(const std::filesystem::path& path, uint32_t sample_rate, uint16_t channels, std::string* error);
    // Appends interleaved samples (a whole number of frames).
    void write(std::span<const int16_t> samples);
    // Finalizes the header; false if any write failed.
    bool close();

    bool is_open() const { return file_ != nullptr; }
    uint64_t frames() const { return data_bytes_ / (2u * channels_); }

private:
    std::FILE* file_ = nullptr;
    uint16_t channels_ = 2;
    uint64_t data_bytes_ = 0;
    bool failed_ = false;
};

}  // namespace redshell
