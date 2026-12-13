#include <algorithm>
#include <fstream>
#include <iostream>

#include "startup_audio.hpp"
int main(int argc, char** argv) {
    if (argc != 6) return 2;
    std::ifstream file(argv[1], std::ios::binary | std::ios::ate);
    if (!file) return 1;
    std::vector<uint8_t> brsar(file.tellg());
    file.seekg(0);
    file.read((char*)brsar.data(), brsar.size());
    for (int i = 0; i < 4; i++) {
        auto actual = i < 2 ? native::startupAudio(brsar, i == 1) : native::idleStartupAudio(brsar, i == 3);
        if (i < 2) {
            auto music = native::titleMusic(brsar, i == 1);
            auto confirm = native::titleConfirm(brsar);
            std::cout << "music length " << music.size() / 2 << ", confirmation " << confirm.size() / 2 << "\n";
            const size_t start = (i ? 135 : 179) * 96 * 2, press = (i ? 1331 : 1347) * 96 * 2;
            for (size_t j = 0; j < actual.size(); ++j) {
                int sample = j >= start ? music.at(j - start) : 0;
                if (j >= press) sample += confirm.at(j - press);
                if (std::clamp(sample, -32768, 32767) != actual[j]) return 1;
            }
        }
        std::ifstream wav(argv[2 + i], std::ios::binary);
        std::vector<int16_t> ref(actual.size());
        wav.seekg(44);
        if (!wav.read((char*)ref.data(), ref.size() * 2)) return 1;
        int diff = 0;
        for (size_t j = 0; j < ref.size(); j++) {
            if (ref[j] != actual[j] && diff++ < 5)
                std::cerr << i << " diff " << j / 2 << " " << ref[j] << " vs " << actual[j] << "\n";
        }
        std::cout << i << " errors " << diff << " of " << actual.size() << "\n";
        if (diff) return 1;
    }
}
