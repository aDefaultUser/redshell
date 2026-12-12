#include "redshell/vk_host.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include <algorithm>
#include <array>
#include <cstdio>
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

bool has_extension(const std::vector<VkExtensionProperties>& extensions, const char* name) {
    return std::ranges::any_of(extensions, [name](const VkExtensionProperties& extension) {
        return std::strcmp(extension.extensionName, name) == 0;
    });
}

bool has_device_extension(VkPhysicalDevice device, const char* name) {
    uint32_t count = 0;
    if (vkEnumerateDeviceExtensionProperties(device, nullptr, &count, nullptr) != VK_SUCCESS) return false;
    std::vector<VkExtensionProperties> extensions(count);
    if (vkEnumerateDeviceExtensionProperties(device, nullptr, &count, extensions.data()) != VK_SUCCESS) return false;
    return has_extension(extensions, name);
}

bool has_instance_extension(const char* name) {
    uint32_t count = 0;
    if (vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr) != VK_SUCCESS) return false;
    std::vector<VkExtensionProperties> extensions(count);
    if (vkEnumerateInstanceExtensionProperties(nullptr, &count, extensions.data()) != VK_SUCCESS) return false;
    return has_extension(extensions, name);
}

// Layered implementations such as MoltenVK (macOS) are only enumerated when the instance
// opts into portability devices, and such a device requires its subset extension enabled.
constexpr const char* kPortabilityEnumeration = "VK_KHR_portability_enumeration";
constexpr const char* kPortabilitySubset = "VK_KHR_portability_subset";

constexpr const char* kValidationLayer = "VK_LAYER_KHRONOS_validation";

bool has_instance_layer(const char* name) {
    uint32_t count = 0;
    if (vkEnumerateInstanceLayerProperties(&count, nullptr) != VK_SUCCESS) return false;
    std::vector<VkLayerProperties> layers(count);
    if (vkEnumerateInstanceLayerProperties(&count, layers.data()) != VK_SUCCESS) return false;
    return std::ranges::any_of(layers, [name](const VkLayerProperties& layer) {
        return std::strcmp(layer.layerName, name) == 0;
    });
}

VKAPI_ATTR VkBool32 VKAPI_CALL on_validation_message(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                                     VkDebugUtilsMessageTypeFlagsEXT,
                                                     const VkDebugUtilsMessengerCallbackDataEXT* data, void* user) {
    const bool is_error = severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    if (is_error) static_cast<std::atomic<uint64_t>*>(user)->fetch_add(1, std::memory_order_relaxed);
    std::fprintf(stderr, "[vulkan] %s: %s\n", is_error ? "error" : "warning", data->pMessage);
    return VK_FALSE;
}

VkCompositeAlphaFlagBitsKHR pick_composite_alpha(VkCompositeAlphaFlagsKHR supported) {
    for (const auto mode : {VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
                            VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR}) {
        if (supported & mode) return mode;
    }
    return VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;  // every surface must support at least one of the above
}

}  // namespace

VkPresentModeKHR choose_present_mode(PresentMode preferred, std::span<const VkPresentModeKHR> available) {
    std::array<VkPresentModeKHR, 2> order{VK_PRESENT_MODE_FIFO_KHR, VK_PRESENT_MODE_FIFO_KHR};
    if (preferred == PresentMode::Immediate) order = {VK_PRESENT_MODE_IMMEDIATE_KHR, VK_PRESENT_MODE_MAILBOX_KHR};
    if (preferred == PresentMode::Mailbox) order = {VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR};
    for (const VkPresentModeKHR mode : order) {
        if (std::ranges::find(available, mode) != available.end()) return mode;
    }
    return VK_PRESENT_MODE_FIFO_KHR;  // every surface supports it
}

const char* present_mode_name(VkPresentModeKHR mode) {
    switch (mode) {
        case VK_PRESENT_MODE_IMMEDIATE_KHR: return "immediate";
        case VK_PRESENT_MODE_MAILBOX_KHR: return "mailbox";
        case VK_PRESENT_MODE_FIFO_KHR: return "fifo";
        case VK_PRESENT_MODE_FIFO_RELAXED_KHR: return "fifo relaxed";
        default: return "other";
    }
}

VkHost::~VkHost() { shutdown(); }

bool VkHost::init(const VkHostConfig& config, std::string* error) {
    shutdown();
    preferred_present_mode_ = config.present_mode;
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
    VkDebugUtilsMessengerCreateInfoEXT messenger{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
    if (config.validation) {
        if (!has_instance_layer(kValidationLayer)) return fail(std::string(kValidationLayer) + " is not installed", error);
        layers.push_back(kValidationLayer);
        extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        messenger.messageSeverity =
            VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        messenger.messageType =
            VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        messenger.pfnUserCallback = &on_validation_message;
        messenger.pUserData = &validation_errors_;
    }

    VkInstanceCreateFlags flags = 0;
    if (has_instance_extension(kPortabilityEnumeration)) {
        extensions.push_back(kPortabilityEnumeration);
        flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
    }

    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = config.title.c_str();
    app.pEngineName = "RedShell";
    app.apiVersion = VK_API_VERSION_1_2;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.flags = flags;
    info.pApplicationInfo = &app;
    info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    info.enabledLayerCount = static_cast<uint32_t>(layers.size());
    info.ppEnabledLayerNames = layers.data();
    if (!check(vkCreateInstance(&info, nullptr, &instance_), "vkCreateInstance", error)) return false;
    if (!config.validation) return true;
    const auto create_messenger = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
        vkGetInstanceProcAddr(instance_, "vkCreateDebugUtilsMessengerEXT"));
    if (create_messenger == nullptr) return fail("vkCreateDebugUtilsMessengerEXT is unavailable", error);
    return check(create_messenger(instance_, &messenger, nullptr, &messenger_), "vkCreateDebugUtilsMessengerEXT",
                 error);
}

bool VkHost::pick_device(std::string* error) {
    uint32_t count = 0;
    vkEnumeratePhysicalDevices(instance_, &count, nullptr);
    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(instance_, &count, devices.data());

    int best_score = -1;
    for (VkPhysicalDevice device : devices) {
        if (surface_ && !has_device_extension(device, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) continue;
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
    std::vector<const char*> extensions;
    if (surface_) extensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    if (has_device_extension(physical_device_, kPortabilitySubset)) extensions.push_back(kPortabilitySubset);
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue_info;
    info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    // GX blending stores a different alpha than it blends with (dual-source blending)
    // and has logic operations. Anisotropic filtering and per-sample shading (MSAA EFB
    // rewrites) are optional enhancements.
    VkPhysicalDeviceFeatures available{};
    vkGetPhysicalDeviceFeatures(physical_device_, &available);
    VkPhysicalDeviceFeatures features{};
    features.dualSrcBlend = available.dualSrcBlend;
    features.logicOp = available.logicOp;
    features.samplerAnisotropy = available.samplerAnisotropy;
    features.sampleRateShading = available.sampleRateShading;
    info.pEnabledFeatures = &features;
    dual_source_blend_ = available.dualSrcBlend;
    logic_op_ = available.logicOp;
    sampler_anisotropy_ = available.samplerAnisotropy;
    sample_rate_shading_ = available.sampleRateShading;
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
    // The display copy holds gamma-encoded colors already: prefer a UNORM format
    // presented as sRGB, then any UNORM color space, then whatever comes first.
    VkSurfaceFormatKHR format = formats[0];
    bool unorm = false;
    for (const auto& candidate : formats) {
        if (candidate.format != VK_FORMAT_B8G8R8A8_UNORM) continue;
        if (candidate.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            format = candidate;
            break;
        }
        if (!unorm) format = candidate;
        unorm = true;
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
    uint32_t mode_count = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(physical_device_, surface_, &mode_count, nullptr);
    std::vector<VkPresentModeKHR> modes(mode_count);
    vkGetPhysicalDeviceSurfacePresentModesKHR(physical_device_, surface_, &mode_count, modes.data());
    modes.resize(mode_count);
    info.presentMode = present_mode_ = choose_present_mode(preferred_present_mode_, modes);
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
    rebuild_swapchain_ = false;
}

bool VkHost::present_ready() const {
    return !rebuild_swapchain_ && swapchain_ != VK_NULL_HANDLE && frame_fence_ != VK_NULL_HANDLE &&
           vkGetFenceStatus(device_, frame_fence_) == VK_SUCCESS;
}

bool VkHost::begin_frame(uint32_t* index, bool* skipped, std::string* error, bool wait) {
    *skipped = true;
    if (!window_) return fail("presenting requires a window", error);
    if (!wait && !present_ready()) return true;
    if (!swapchain_ || rebuild_swapchain_) {
        destroy_swapchain();
        if (!create_swapchain(error)) return false;
        if (!swapchain_) return true;  // still minimized
    }
    vkWaitForFences(device_, 1, &frame_fence_, VK_TRUE, UINT64_MAX);
    last_acquire_ =
        vkAcquireNextImageKHR(device_, swapchain_, wait ? UINT64_MAX : 0, image_available_, VK_NULL_HANDLE, index);
    if (last_acquire_ == VK_TIMEOUT || last_acquire_ == VK_NOT_READY) return true;
    if (last_acquire_ == VK_ERROR_OUT_OF_DATE_KHR) {
        if (wait) destroy_swapchain();
        return true;  // recreated on the next call that waits
    }
    if (last_acquire_ != VK_SUBOPTIMAL_KHR && !check(last_acquire_, "vkAcquireNextImageKHR", error)) return false;
    vkResetFences(device_, 1, &frame_fence_);

    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkResetCommandBuffer(command_buffer_, 0);
    vkBeginCommandBuffer(command_buffer_, &begin);
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = images_[*index];
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    // Matches the submit's wait stage, so the layout change waits for image acquisition.
    vkCmdPipelineBarrier(command_buffer_, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0,
                         nullptr, 0, nullptr, 1, &barrier);
    *skipped = false;
    return true;
}

bool VkHost::end_frame(uint32_t index, VkResult acquired, bool* skipped, std::string* error, bool wait) {
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = images_[index];
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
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
        // Rebuild the swapchain before the next frame. An out of date one did not take this one.
        if (skipped) *skipped = presented == VK_ERROR_OUT_OF_DATE_KHR;
        if (wait) {
            destroy_swapchain();
        } else {
            rebuild_swapchain_ = true;
        }
        return true;
    }
    return check(presented, "vkQueuePresentKHR", error);
}

bool VkHost::present_clear(float r, float g, float b, std::string* error, bool* skipped, bool wait) {
    uint32_t index = 0;
    bool nothing = false;
    const bool ok = begin_frame(&index, &nothing, error, wait);
    if (skipped) *skipped = ok && nothing;
    if (!ok || nothing) return ok;
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    const VkClearColorValue color{{r, g, b, 1.0f}};
    vkCmdClearColorImage(command_buffer_, images_[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &range);
    bool end_skipped = false;
    const bool presented = end_frame(index, last_acquire_, &end_skipped, error, wait);
    if (skipped) *skipped = presented && end_skipped;
    return presented;
}

bool VkHost::present_image(VkImage image, uint32_t width, uint32_t height, float aspect, std::string* error,
                           bool* skipped, bool wait) {
    uint32_t index = 0;
    bool nothing = false;
    const bool ok = begin_frame(&index, &nothing, error, wait);
    if (skipped) *skipped = ok && nothing;
    if (!ok || nothing) return ok;
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    const VkClearColorValue black{{0.0f, 0.0f, 0.0f, 1.0f}};
    vkCmdClearColorImage(command_buffer_, images_[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &range);

    // The largest rectangle of the requested aspect that fits, centered.
    const float window_aspect = static_cast<float>(extent_.width) / static_cast<float>(extent_.height);
    uint32_t w = extent_.width, h = extent_.height;
    if (window_aspect > aspect) {
        w = static_cast<uint32_t>(static_cast<float>(h) * aspect + 0.5f);
    } else {
        h = static_cast<uint32_t>(static_cast<float>(w) / aspect + 0.5f);
    }
    const int32_t x0 = static_cast<int32_t>((extent_.width - w) / 2), y0 = static_cast<int32_t>((extent_.height - h) / 2);
    if (w > 0 && h > 0 && width > 0 && height > 0) {
        // The clear and the blit both write the image: order them.
        VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(command_buffer_, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1,
                             &barrier, 0, nullptr, 0, nullptr);
        VkImageBlit blit{};
        blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.srcOffsets[1] = {static_cast<int32_t>(width), static_cast<int32_t>(height), 1};
        blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.dstOffsets[0] = {x0, y0, 0};
        blit.dstOffsets[1] = {x0 + static_cast<int32_t>(w), y0 + static_cast<int32_t>(h), 1};
        vkCmdBlitImage(command_buffer_, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, images_[index],
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
    }
    bool end_skipped = false;
    const bool presented = end_frame(index, last_acquire_, &end_skipped, error, wait);
    if (skipped) *skipped = presented && end_skipped;
    return presented;
}

void VkHost::set_title(const std::string& title) {
    if (window_) SDL_SetWindowTitle(window_, title.c_str());
}

bool VkHost::poll_events(const std::function<void(const SDL_Event&)>& handler) {
    if (!sdl_initialized_) return true;  // headless: there is no window to close
    SDL_Event event;
    bool running = true;
    while (SDL_PollEvent(&event)) {
        if (handler) handler(event);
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
    if (messenger_) {
        const auto destroy_messenger = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(instance_, "vkDestroyDebugUtilsMessengerEXT"));
        if (destroy_messenger) destroy_messenger(instance_, messenger_, nullptr);
    }
    if (instance_) vkDestroyInstance(instance_, nullptr);
    if (window_) SDL_DestroyWindow(window_);
    if (sdl_initialized_) SDL_QuitSubSystem(SDL_INIT_VIDEO);
    command_pool_ = VK_NULL_HANDLE;
    device_ = VK_NULL_HANDLE;
    queue_ = VK_NULL_HANDLE;
    surface_ = VK_NULL_HANDLE;
    messenger_ = VK_NULL_HANDLE;
    instance_ = VK_NULL_HANDLE;
    physical_device_ = VK_NULL_HANDLE;
    window_ = nullptr;
    sdl_initialized_ = false;
    device_name_.clear();
}

}  // namespace redshell
