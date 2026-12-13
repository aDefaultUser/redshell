#include "intro.hpp"
#include "strap.hpp"

#include <openssl/evp.h>

#include <charconv>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string_view>

int main(int argc, char** argv) try {
    if (argc != 4) throw std::invalid_argument("usage: intro ASSET.szs pal|retro PRESS_OR_ZERO");
    const std::string_view edition = argv[2], press = argv[3];
    if (edition != "pal" && edition != "retro") throw std::invalid_argument("Unknown edition");
    unsigned start;
    auto parsed = std::from_chars(press.data(),press.data()+press.size(),start);
    if (parsed.ec != std::errc{} || parsed.ptr != press.data()+press.size())
        throw std::invalid_argument("Expected confirm tick or zero for timeout");
    using port::opening::Edition;
    native::Intro intro(edition == "pal" ? Edition::pal : Edition::retro);
    native::StrapRenderer renderer(argv[1]);
    std::cout << "retrace\twidth\theight\trgba_sha256\n";
    // In the PAL recordings the first display copy becomes visible at retrace four.
    unsigned retrace = 1;
    while (retrace < 4) std::cout << retrace++ << "\t0\t0\t-\n";
    while (!intro.finished()) {
        auto display = intro.advance(retrace == start);
        const auto rgba = renderer.draw(display.image, display.blackAlpha);
        unsigned char digest[EVP_MAX_MD_SIZE];
        unsigned length = 0;
        if (EVP_Digest(rgba.data(),rgba.size(),digest,&length,EVP_sha256(),nullptr) != 1 || length != 32)
            throw std::runtime_error("Display hashing failed");
        std::cout << retrace << '\t' << renderer.width << '\t' << renderer.height << '\t';
        std::cout << std::hex << std::setfill('0');
        for (unsigned i=0;i<length;++i) std::cout << std::setw(2) << int(digest[i]);
        std::cout << std::dec << '\n';
        if (++retrace > 1500) throw std::runtime_error("Opening failed to advance");
    }
    std::cout.flush();
    return std::cout ? 0 : 1;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
