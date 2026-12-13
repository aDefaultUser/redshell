#pragma once
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <span>
#include <stdexcept>

namespace native {
class WaveWriter {
    std::ofstream file;
    std::uint32_t bytes{};
    void little(std::uint32_t n,int length=4){
        for(int i=0;i<length;++i)file.put(char((n>>(8*i))&255));
    }
public:
    explicit WaveWriter(const std::filesystem::path& path) {
        file.exceptions(std::ios::badbit|std::ios::failbit);
        file.open(path,std::ios::binary);
        file.write("RIFF",4);little(0);file.write("WAVEfmt ",8);
        little(16);little(1,2);little(2,2);little(32000);little(128000);
        little(4,2);little(16,2);file.write("data",4);little(0);
    }
    void append(std::span<const std::int16_t> samples) {
        if(samples.size()%2 || samples.size_bytes()>0xffffffffu-36-bytes)
            throw std::runtime_error("Invalid stereo recording size");
        for(auto v:samples) little(std::uint16_t(v),2);
        bytes+=samples.size_bytes();
    }
    void finish(){
        file.seekp(4);little(36+bytes);
        file.seekp(40);little(bytes);
        file.close();
    }
};
}  // namespace native
