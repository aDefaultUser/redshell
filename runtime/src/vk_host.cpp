#include "redshell/vk_host.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include <algorithm>
#include <cstring>

namespace redshell {
namespace {

bool check(VkResult result, const char* what, std::string* error) {
    if (result == VK_SUCCESS) return true;
    if (error) *error = std::string(what) + " failed (VkResult " + std::to_string(result) + ")";
    return false;
}

bool fail(const std::string& message, std::string* error) {
    if (error) *error = message;
    return false;
}

bool has_swapchain_extension(VkPhysicalDevice device) {
    uint32_t count = 0;
    if (vkEnumerateDeviceExtensionProperties(device, nullptr, &count, nullptr) != VK_SUCCESS) return false;
    std::vector<VkExtensionProperties> extensions(count);
    if (vkEnumerateDeviceExtensionProperties(device, nullptr, &count, extensions.data()) != VK_SUCCESS) return false;
    return std::ranges::any_of(extensions, [](const VkExtensionProperties& extension) {
        return std::strcmp(extension.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0;
    });
}

VkCompositeAlphaFlagBitsKHR pick_composite_alpha(VkCompositeAlphaFlagsKHR supported) {
    for (const auto mode : {VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
                            VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR}) {
        if (supported & mode) return mode;
    }
    return VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;  // every surface must support at least one of the above
}

}  // namespace

VkHost::~VkHost() { shutdown(); }

bool VkHost::init(const VkHostConfig& config, std::string* error) {
    shutdown();
    bool ok = true;
    if (!config.headless) {
        if (!SDL_Init(SDL_INIT_VIDEO)) return fail(std::string("SDL_Init: ") + SDL_GetError(), error);
        sdl_initialized_ = true;
        window_ = SDL_CreateWindow(config.title.c_str(), static_cast<int>(config.width),
                                   static_cast<int>(config.height), SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE);
        ok = window_ != nullptr || fail(std::string("SDL_CreateWindow: ") + SDL_GetError(), error);
    }
    ok = ok && create_instance(config, error);
    if (ok && window_ && !SDL_Vulkan_CreateSurface(window_, instance_, nullptr, &surface_)) {
        ok = fail(std::string("SDL_Vulkan_CreateSurface: ") + SDL_GetError(), error);
    }
    ok = ok && pick_device(error) && create_device(error);
    if (ok && window_) ok = create_swapchain(error);
    if (!ok) shutdown();
    return ok;
}

bool VkHost::create_instance(const VkHostConfig& config, std::string* error) {
    std::vector<const char*> extensions;
    if (window_) {
        Uint32 count = 0;
        const char* const* names = SDL_Vulkan_GetInstanceExtensions(&count);
        if (!names) return fail(std::string("SDL_Vulkan_GetInstanceExtensions: ") + SDL_GetError(), error);
        extensions.assign(names, names + count);
    }
    std::vector<const char*> layers;
    if (config.validation) layers.push_back("VK_LAYER_KHRONOS_validation");

    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = config.title.c_str();
    app.pEngineName = "RedShell";
    app.apiVersion = VK_API_VERSION_1_2;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &app;
    info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    info.enabledLayerCount = static_cast<uint32_t>(layers.size());
    info.ppEnabledLayerNames = layers.data();
    return check(vkCreateInstance(&info, nullptr, &instance_), "vkCreateInstance", error);
}

bool VkHost::pick_device(std::string* error) {
    uint32_t count = 0;
    vkEnumeratePhysicalDevices(instance_, &count, nullptr);
    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(instance_, &count, devices.data());

    int best_score = -1;
    for (VkPhysicalDevice device : devices) {
        if (surface_ && !has_swapchain_extension(device)) continue;
        uint32_t family_count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(device, &family_count, nullptr);
        std::vector<VkQueueFamilyProperties> families(family_count);
        vkGetPhysicalDeviceQueueFamilyProperties(device, &family_count, families.data());
        for (uint32_t family = 0; family < family_count; ++family) {
            VkBool32 present = surface_ ? VK_FALSE : VK_TRUE;
            if (surface_ &&
                vkGetPhysicalDeviceSurfaceSupportKHR(device, family, surface_, &present) != VK_SUCCESS) {
                present = VK_FALSE;
            }
            if (!(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT) || !present) continue;
            VkPhysicalDeviceProperties properties;
            vkGetPhysicalDeviceProperties(device, &properties);
            const int score = properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU     ? 3
                              : properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2
                                                                                                : 1;
            if (score > best_score) {
                best_score = score;
                physical_device_ = device;
                queue_family_ = family;
                device_name_ = properties.deviceName;
            }
            break;
        }
    }
    return physical_device_ != VK_NULL_HANDLE ||
           fail(surface_ ? "no Vulkan device with a presentable graphics queue and VK_KHR_swapchain"
                         : "no Vulkan device with a graphics queue",
                error);
}

bool VkHost::create_device(std::string* error) {
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueFamilyIndex = queue_family_;
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    const char* swapchain_extension = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue_info;
    info.enabledExtensionCount = surface_ ? 1 : 0;
    info.ppEnabledExtensionNames = surface_ ? &swapchain_extension : nullptr;
    if (!check(vkCreateDevice(physical_device_, &info, nullptr, &device_), "vkCreateDevice", error)) return false;
    vkGetDeviceQueue(device_, queue_family_, 0, &queue_);

    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool_info.queueFamilyIndex = queue_family_;
    return check(vkCreateCommandPool(device_, &pool_info, nullptr, &command_pool_), "vkCreateCommandPool", error);
}

bool VkHost::create_swapchain(std::string* error) {
    // Anything created before a failure is released, so the next frame can retry cleanly.
    if (create_swapchain_resources(error)) return true;
    destroy_swapchain();
    return false;
}

bool VkHost::create_swapchain_resources(std::string* error) {
    VkSurfaceCapabilitiesKHR caps{};
    if (!check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_device_, surface_, &caps),
               "vkGetPhysicalDeviceSurfaceCapabilitiesKHR", error)) {
        return false;
    }
    if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
        return fail("swapchain images do not support transfer writes", error);
    }
    uint32_t format_count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical_device_, surface_, &format_count, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(format_count);
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical_device_, surface_, &format_count, formats.data());
    if (formats.empty()) return fail("surface reports no formats", error);
    VkSurfaceFormatKHR format = formats[0];
    for (const auto& candidate : formats) {
        if (candidate.format == VK_FORMAT_B8G8R8A8_UNORM) format = candidate;
    }

    extent_ = caps.currentExtent;
    if (extent_.width == UINT32_MAX) {
        int width = 0, height = 0;
        SDL_GetWindowSizeInPixels(window_, &width, &height);
        if (width <= 0 || height <= 0) {
            extent_ = {0, 0};
            return true;  // minimized; retry on the next frame
        }
        extent_ = {std::clamp(static_cast<uint32_t>(width), caps.minImageExtent.width, caps.maxImageExtent.width),
                   std::clamp(static_cast<uint32_t>(height), caps.minImageExtent.height, caps.maxImageExtent.height)};
    }
    if (extent_.width == 0 || extent_.height == 0) return true;  // minimized; retry on the next frame

    VkSwapchainCreateInfoKHR info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    info.surface = surface_;
    info.minImageCount =
        caps.maxImageCount ? std::min(caps.minImageCount + 1, caps.maxImageCount) : caps.minImageCount + 1;
    info.imageFormat = format.format;
    info.imageColorSpace = format.colorSpace;
    info.imageExtent = extent_;
    info.imageArrayLayers = 1;
    info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.preTransform = caps.currentTransform;
    info.compositeAlpha = pick_composite_alpha(caps.supportedCompositeAlpha);
    info.presentMode = VK_PRESENT_MODE_FIFO_KHR;  // always available
    info.clipped = VK_TRUE;
    if (!check(vkCreateSwapchainKHR(device_, &info, nullptr, &swapchain_), "vkCreateSwapchainKHR", error)) return false;

    uint32_t image_count = 0;
    vkGetSwapchainImagesKHR(device_, swapchain_, &image_count, nullptr);
    images_.resize(image_count);
    vkGetSwapchainImagesKHR(device_, swapchain_, &image_count, images_.data());

    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    alloc.commandPool = command_pool_;
    alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc.commandBufferCount = 1;
    VkSemaphoreCreateInfo semaphore_info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fence_info.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    render_finished_.assign(image_count, VK_NULL_HANDLE);
    bool ok =
        check(vkAllocateCommandBuffers(device_, &alloc, &command_buffer_), "vkAllocateCommandBuffers", error) &&
        check(vkCreateSemaphore(device_, &semaphore_info, nullptr, &image_available_), "vkCreateSemaphore", error) &&
        check(vkCreateFence(device_, &fence_info, nullptr, &frame_fence_), "vkCreateFence", error);
    for (auto& semaphore : render_finished_) {
        ok = ok && check(vkCreateSemaphore(device_, &semaphore_info, nullptr, &semaphore), "vkCreateSemaphore", error);
    }
    return ok;
}

void VkHost::destroy_swapchain() {
    if (!device_) return;
    vkDeviceWaitIdle(device_);
    for (VkSemaphore semaphore : render_finished_) {
        if (semaphore) vkDestroySemaphore(device_, semaphore, nullptr);
    }
    render_finished_.clear();
    if (image_available_) vkDestroySemaphore(device_, image_available_, nullptr);
    if (frame_fence_) vkDestroyFence(device_, frame_fence_, nullptr);
    if (command_buffer_) vkFreeCommandBuffers(device_, command_pool_, 1, &command_buffer_);
    if (swapchain_) vkDestroySwapchainKHR(device_, swapchain_, nullptr);
    image_available_ = VK_NULL_HANDLE;
    frame_fence_ = VK_NULL_HANDLE;
    command_buffer_ = VK_NULL_HANDLE;
    swapchain_ = VK_NULL_HANDLE;
    images_.clear();
}

bool VkHost::present_clear(float r, float g, float b, std::string* error) {
    if (!window_) return fail("present_clear requires a window", error);
    if (!swapchain_) {
        destroy_swapchain();
        if (!create_swapchain(error)) return false;
        if (!swapchain_) return true;  // still minimized
    }
    vkWaitForFences(device_, 1, &frame_fence_, VK_TRUE, UINT64_MAX);
    uint32_t index = 0;
    VkResult acquired =
        vkAcquireNextImageKHR(device_, swapchain_, UINT64_MAX, image_available_, VK_NULL_HANDLE, &index);
    if (acquired == VK_ERROR_OUT_OF_DATE_KHR) {
        destroy_swapchain();
        return true;  // recreated on the next call
    }
    if (acquired != VK_SUBOPTIMAL_KHR && !check(acquired, "vkAcquireNextImageKHR", error)) return false;
    vkResetFences(device_, 1, &frame_fence_);

    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkResetCommandBuffer(command_buffer_, 0);
    vkBeginCommandBuffer(command_buffer_, &begin);
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = images_[index];
    barrier.subresourceRange = range;
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    // Matches the submit's wait stage, so the layout change waits for image acquisition.
    vkCmdPipelineBarrier(command_buffer_, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0,
                         nullptr, 0, nullptr, 1, &barrier);
    const VkClearColorValue color{{r, g, b, 1.0f}};
    vkCmdClearColorImage(command_buffer_, images_[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &range);
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = 0;
    vkCmdPipelineBarrier(command_buffer_, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0,
                         nullptr, 0, nullptr, 1, &barrier);
    vkEndCommandBuffer(command_buffer_);

    const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = &image_available_;
    submit.pWaitDstStageMask = &wait_stage;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &command_buffer_;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &render_finished_[index];
    if (!check(vkQueueSubmit(queue_, 1, &submit, frame_fence_), "vkQueueSubmit", error)) {
        // The fence was reset and will never signal; rebuild the frame resources next time.
        destroy_swapchain();
        return false;
    }

    VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    present.waitSemaphoreCount = 1;
    present.pWaitSemaphores = &render_finished_[index];
    present.swapchainCount = 1;
    present.pSwapchains = &swapchain_;
    present.pImageIndices = &index;
    const VkResult presented = vkQueuePresentKHR(queue_, &present);
    if (acquired == VK_SUBOPTIMAL_KHR || presented == VK_ERROR_OUT_OF_DATE_KHR || presented == VK_SUBOPTIMAL_KHR) {
        // Present has already queued the frame; rebuild the swapchain before the next one.
        destroy_swapchain();
        return true;
    }
    return check(presented, "vkQueuePresentKHR", error);
}

bool VkHost::poll_events() {
    if (!sdl_initialized_) return true;  // headless: there is no window to close
    SDL_Event event;
    bool running = true;
    while (SDL_PollEvent(&event)) {
        if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) running = false;
        if (event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) destroy_swapchain();
    }
    return running;
}

void VkHost::shutdown() {
    destroy_swapchain();
    if (device_) {
        if (command_pool_) vkDestroyCommandPool(device_, command_pool_, nullptr);
        vkDestroyDevice(device_, nullptr);
    }
    if (surface_) SDL_Vulkan_DestroySurface(instance_, surface_, nullptr);
    if (instance_) vkDestroyInstance(instance_, nullptr);
    if (window_) SDL_DestroyWindow(window_);
    if (sdl_initialized_) SDL_QuitSubSystem(SDL_INIT_VIDEO);
    command_pool_ = VK_NULL_HANDLE;
    device_ = VK_NULL_HANDLE;
    queue_ = VK_NULL_HANDLE;
    surface_ = VK_NULL_HANDLE;
    instance_ = VK_NULL_HANDLE;
    physical_device_ = VK_NULL_HANDLE;
    window_ = nullptr;
    sdl_initialized_ = false;
    device_name_.clear();
}

}  // namespace redshell
