// Opens a Vulkan window and presents a few hundred cleared frames.
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "redshell/vk_host.h"

int main(int argc, char** argv) {
    const int frames = argc > 1 ? std::atoi(argv[1]) : 300;
    redshell::VkHost host;
    std::string error;
    if (!host.init({.title = "RedShell Vulkan smoke test"}, &error)) {
        std::fprintf(stderr, "init failed: %s\n", error.c_str());
        return 1;
    }
    std::printf("Vulkan device: %s\n", host.device_name().c_str());
    for (int frame = 0; frame < frames && host.poll_events(); ++frame) {
        const float t = static_cast<float>(frame) / 60.0f;
        if (!host.present_clear(0.6f + 0.4f * std::sin(t), 0.05f, 0.05f, &error)) {
            std::fprintf(stderr, "present failed: %s\n", error.c_str());
            return 1;
        }
    }
    std::printf("presented %d frames\n", frames);
    return 0;
}
