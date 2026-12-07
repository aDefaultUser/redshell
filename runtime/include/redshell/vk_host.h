#pragma once

// Minimal native Vulkan + SDL3 host: instance, physical/logical device, and
// (when not headless) an SDL window, surface and swapchain that can present a
// cleared frame. The future GX backend builds on these handles.

#include <vulkan/vulkan.h>

#include <cstdint>
#include <string>
#include <vector>

struct SDL_Window;

namespace redshell {

struct VkHostConfig {
    std::string title = "RedShell";
    uint32_t width = 1280;
    uint32_t height = 720;
    // Headless hosts skip SDL entirely: no window, surface or swapchain.
    bool headless = false;
    bool validation = false;
};

class VkHost {
public:
    VkHost() = default;
    ~VkHost();
    VkHost(const VkHost&) = delete;
    VkHost& operator=(const VkHost&) = delete;

    // Returns false and fills `error` if any step fails; partial state is released.
    bool init(const VkHostConfig& config, std::string* error);
    void shutdown();

    // Pumps SDL events; returns false once the window has been closed.
    bool poll_events();
    // Clears the next swapchain image to the given color and presents it.
    bool present_clear(float r, float g, float b, std::string* error);

    VkInstance instance() const { return instance_; }
    VkPhysicalDevice physical_device() const { return physical_device_; }
    VkDevice device() const { return device_; }
    VkQueue queue() const { return queue_; }
    uint32_t queue_family() const { return queue_family_; }
    const std::string& device_name() const { return device_name_; }
    bool headless() const { return window_ == nullptr; }

private:
    bool create_instance(const VkHostConfig& config, std::string* error);
    bool pick_device(std::string* error);
    bool create_device(std::string* error);
    bool create_swapchain(std::string* error);
    bool create_swapchain_resources(std::string* error);
    void destroy_swapchain();

    SDL_Window* window_ = nullptr;
    bool sdl_initialized_ = false;
    VkInstance instance_ = VK_NULL_HANDLE;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_device_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    uint32_t queue_family_ = 0;
    std::string device_name_;

    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkExtent2D extent_{};
    std::vector<VkImage> images_;
    VkCommandPool command_pool_ = VK_NULL_HANDLE;
    VkCommandBuffer command_buffer_ = VK_NULL_HANDLE;
    VkSemaphore image_available_ = VK_NULL_HANDLE;
    std::vector<VkSemaphore> render_finished_;  // one per swapchain image
    VkFence frame_fence_ = VK_NULL_HANDLE;
};

}  // namespace redshell
