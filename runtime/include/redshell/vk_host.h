#pragma once

// Native Vulkan + SDL3 host: instance, physical/logical device, and (when not
// headless) an SDL window, surface and swapchain. The GX renderer draws with these
// handles and presents its frames through present_image().

#include <vulkan/vulkan.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

struct SDL_Window;
union SDL_Event;

namespace redshell {

// How frames reach the screen. FIFO waits for the vertical blank; IMMEDIATE (may tear)
// and MAILBOX (replaces a queued frame) never block, so frame rates can exceed the
// display's refresh rate.
enum class PresentMode { Fifo, Immediate, Mailbox };

// The first of the preferred mode's fallbacks the surface supports: IMMEDIATE, then
// MAILBOX, then FIFO for Immediate; MAILBOX, then IMMEDIATE, then FIFO for Mailbox;
// FIFO (always supported) for Fifo.
VkPresentModeKHR choose_present_mode(PresentMode preferred, std::span<const VkPresentModeKHR> available);
const char* present_mode_name(VkPresentModeKHR mode);

struct VkHostConfig {
    std::string title = "RedShell";
    uint32_t width = 1280;
    uint32_t height = 720;
    // Headless hosts skip SDL entirely: no window, surface or swapchain.
    bool headless = false;
    // Enables VK_LAYER_KHRONOS_validation (init fails if it is not installed) and counts
    // the errors it reports; each message is printed to stderr.
    bool validation = false;
    PresentMode present_mode = PresentMode::Fifo;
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

    // Pumps SDL events, passing each to `handler`; returns false once the window has been closed.
    bool poll_events(const std::function<void(const SDL_Event&)>& handler = {});
    // Clears the next swapchain image to the given color and presents it. `skipped`, if
    // given, is set when nothing reached the window (minimized, out of date), or, without
    // `wait`, when no swapchain image is free right now.
    bool present_clear(float r, float g, float b, std::string* error, bool* skipped = nullptr, bool wait = true);
    // Scales `image` (in TRANSFER_SRC_OPTIMAL, `width` x `height` used) into the window
    // at `aspect` (width / height), letterboxed or pillarboxed on black, and presents it.
    // Work that wrote the image must have been submitted to queue() before. `skipped` as
    // for present_clear().
    bool present_image(VkImage image, uint32_t width, uint32_t height, float aspect, std::string* error,
                       bool* skipped = nullptr, bool wait = true);
    // Whether the last present has finished on the GPU: the next one would not wait for it.
    bool present_ready() const;
    SDL_Window* window() const { return window_; }

    VkInstance instance() const { return instance_; }
    VkPhysicalDevice physical_device() const { return physical_device_; }
    VkDevice device() const { return device_; }
    VkQueue queue() const { return queue_; }
    uint32_t queue_family() const { return queue_family_; }
    const std::string& device_name() const { return device_name_; }
    bool headless() const { return window_ == nullptr; }
    // Optional device features, enabled when the device has them.
    bool dual_source_blend() const { return dual_source_blend_; }
    bool logic_op() const { return logic_op_; }
    bool sampler_anisotropy() const { return sampler_anisotropy_; }
    bool sample_rate_shading() const { return sample_rate_shading_; }
    // The present mode of the current swapchain (FIFO before one exists).
    VkPresentModeKHR present_mode() const { return present_mode_; }
    // Sets the window title (no-op when headless).
    void set_title(const std::string& title);
    // Errors reported by the validation layer so far (always 0 without validation).
    uint64_t validation_errors() const { return validation_errors_.load(std::memory_order_relaxed); }

private:
    bool create_instance(const VkHostConfig& config, std::string* error);
    bool pick_device(std::string* error);
    bool create_device(std::string* error);
    bool create_swapchain(std::string* error);
    bool create_swapchain_resources(std::string* error);
    void destroy_swapchain();
    // Acquires a swapchain image and begins its command buffer; `skipped` (no error) when
    // there is nothing to draw to right now (minimized, out of date). Without `wait` it
    // also skips instead of waiting for the last present or a free image, and leaves
    // rebuilding the swapchain to the next call that waits.
    bool begin_frame(uint32_t* index, bool* skipped, std::string* error, bool wait = true);
    // Submits and presents; `skipped` (no error) when the swapchain was out of date and the
    // image was not presented. Without `wait`, a swapchain that needs rebuilding is only
    // flagged, so the rebuild's vkDeviceWaitIdle happens in the next begin_frame that waits.
    bool end_frame(uint32_t index, VkResult acquired, bool* skipped, std::string* error, bool wait = true);

    SDL_Window* window_ = nullptr;
    bool sdl_initialized_ = false;
    VkInstance instance_ = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger_ = VK_NULL_HANDLE;
    std::atomic<uint64_t> validation_errors_{0};
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_device_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    uint32_t queue_family_ = 0;
    std::string device_name_;
    bool dual_source_blend_ = false;
    bool logic_op_ = false;
    bool sampler_anisotropy_ = false;
    bool sample_rate_shading_ = false;

    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkExtent2D extent_{};
    std::vector<VkImage> images_;
    VkCommandPool command_pool_ = VK_NULL_HANDLE;
    VkCommandBuffer command_buffer_ = VK_NULL_HANDLE;
    VkSemaphore image_available_ = VK_NULL_HANDLE;
    std::vector<VkSemaphore> render_finished_;  // one per swapchain image
    VkFence frame_fence_ = VK_NULL_HANDLE;
    VkResult last_acquire_ = VK_SUCCESS;
    bool rebuild_swapchain_ = false;
    PresentMode preferred_present_mode_ = PresentMode::Fifo;
    VkPresentModeKHR present_mode_ = VK_PRESENT_MODE_FIFO_KHR;
};

}  // namespace redshell
