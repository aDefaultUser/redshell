#include "redshell/wav.h"

#include <algorithm>
#include <cstring>

namespace redshell {
namespace {

void put16(uint8_t* at, uint32_t value) {
    at[0] = static_cast<uint8_t>(value);
    at[1] = static_cast<uint8_t>(value >> 8);
}

void put32(uint8_t* at, uint32_t value) {
    put16(at, value);
    put16(at + 2, value >> 16);
}

// The canonical 44-byte RIFF/WAVE header for PCM data of `data_bytes`.
void make_header(uint8_t header[44], uint32_t sample_rate, uint16_t channels, uint32_t data_bytes) {
    std::memcpy(header, "RIFF", 4);
    put32(header + 4, 36 + data_bytes);
    std::memcpy(header + 8, "WAVEfmt ", 8);
    put32(header + 16, 16);
    put16(header + 20, 1);  // PCM
    put16(header + 22, channels);
    put32(header + 24, sample_rate);
    put32(header + 28, sample_rate * channels * 2);
    put16(header + 32, channels * 2);
    put16(header + 34, 16);
    std::memcpy(header + 36, "data", 4);
    put32(header + 40, data_bytes);
}

}  // namespace

WavWriter::~WavWriter() { close(); }

bool WavWriter::open(const std::filesystem::path& path, uint32_t sample_rate, uint16_t channels, std::string* error) {
    close();
    if (channels == 0 || sample_rate == 0) {
        if (error) *error = "a WAV file needs at least one channel and a nonzero sample rate";
        return false;
    }
#ifdef _WIN32
    file_ = _wfopen(path.c_str(), L"wb");
#else
    file_ = std::fopen(path.c_str(), "wb");
#endif
    if (file_ == nullptr) {
        if (error) *error = "cannot create " + path.string();
        return false;
    }
    channels_ = channels;
    data_bytes_ = 0;
    failed_ = false;
    uint8_t header[44];
    make_header(header, sample_rate, channels, 0);
    if (std::fwrite(header, sizeof header, 1, file_) != 1) {
        std::fclose(file_);
        file_ = nullptr;
        if (error) *error = "cannot write the header of " + path.string();
        return false;
    }
    return true;
}

void WavWriter::write(std::span<const int16_t> samples) {
    if (file_ == nullptr || failed_) return;
    uint8_t buffer[1024];
    size_t done = 0;
    while (done < samples.size()) {
        const size_t count = std::min(samples.size() - done, sizeof buffer / 2);
        for (size_t i = 0; i < count; ++i) put16(buffer + 2 * i, static_cast<uint16_t>(samples[done + i]));
        failed_ |= std::fwrite(buffer, 2, count, file_) != count;
        done += count;
    }
    data_bytes_ += samples.size() * 2;
}

bool WavWriter::close() {
    if (file_ == nullptr) return !failed_;
    // RIFF sizes are 32 bits; a longer recording keeps its data but caps the header,
    // at a whole number of frames.
    const uint32_t stride = 2u * channels_;
    const uint32_t max_bytes = (0xFFFFFFFFu - 36) / stride * stride;
    const uint32_t data_bytes = static_cast<uint32_t>(std::min<uint64_t>(data_bytes_, max_bytes));
    uint8_t sizes[4];
    put32(sizes, 36 + data_bytes);
    failed_ |= std::fseek(file_, 4, SEEK_SET) != 0 || std::fwrite(sizes, 4, 1, file_) != 1;
    put32(sizes, data_bytes);
    failed_ |= std::fseek(file_, 40, SEEK_SET) != 0 || std::fwrite(sizes, 4, 1, file_) != 1;
    failed_ |= std::fclose(file_) != 0;
    file_ = nullptr;
    return !failed_;
}

}  // namespace redshell
