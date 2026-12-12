#include "gx/vk_renderer.h"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstring>

#include "gx/shaders.h"
#include "gx/texture.h"

namespace redshell::gx {
namespace {

constexpr VkDeviceSize kVertexBytes = 32u << 20;
// A recorded frame keeps its vertices in chunks of this size, up to kMaxRecordChunks.
constexpr VkDeviceSize kRecordChunkBytes = 16u << 20;
constexpr size_t kMaxRecordChunks = 16;
constexpr VkDeviceSize kUniformBytes = 8u << 20;
constexpr VkDeviceSize kStagingBytes = 32u << 20;
constexpr uint32_t kDisplayMaxHeight = 1024;  // in GX lines
constexpr uint32_t kSetsPerPool = 1024;
constexpr VkFormat kColorFormat = VK_FORMAT_R8G8B8A8_UNORM;
constexpr VkFormat kDepthFormat = VK_FORMAT_D32_SFLOAT;
// GX treats clockwise triangles (on screen) as front facing; the EFB mapping keeps
// screen orientation (y down in both), so Vulkan sees the same winding.
constexpr VkFrontFace kFrontFace = VK_FRONT_FACE_CLOCKWISE;
// Reconstructible textures not sampled for this many frames are released.
constexpr uint64_t kTextureLifetime = 600;

bool check(VkResult result, const char* what, std::string* error) {
    if (result == VK_SUCCESS) return true;
    if (error) *error = std::string(what) + " failed (VkResult " + std::to_string(result) + ")";
    return false;
}

// The XXH64 round. Its rotate also keeps compilers from vectorizing the 64-bit multiplies,
// which baseline x86-64 can only emulate.
uint64_t hash_round(uint64_t hash, uint64_t word) {
    hash += word * 0xC2B2AE3D27D4EB4Full;
    return std::rotl(hash, 31) * 0x9E3779B185EBCA87ull;
}

// Every texture a frame samples is hashed again each frame (megabytes in a race), so the
// bulk goes through four independent lanes: one dependent multiply chain is about four
// times slower.
uint64_t hash_bytes(const uint8_t* data, size_t size, uint64_t seed = 0x9E3779B97F4A7C15ull) {
    auto word_at = [data](size_t i) {
        uint64_t word;
        std::memcpy(&word, data + i, 8);
        return word;
    };
    const uint64_t start = seed ^ (size * 0xFF51AFD7ED558CCDull);
    uint64_t lanes[4] = {start, start + 0x9E3779B97F4A7C15ull, start + 0x3C6EF372FE94F82Aull,
                         start + 0xDAA66D2C7DDF743Full};
    size_t i = 0;
    for (; i + 32 <= size; i += 32) {
        for (int lane = 0; lane < 4; ++lane) lanes[lane] = hash_round(lanes[lane], word_at(i + 8 * lane));
    }
    uint64_t hash = lanes[0];
    for (int lane = 1; lane < 4; ++lane) hash = hash_round(hash, lanes[lane]);
    for (; i + 8 <= size; i += 8) hash = hash_round(hash, word_at(i));
    for (; i < size; ++i) hash = hash_round(hash, data[i]);
    hash ^= hash >> 32;
    return hash * 0xC4CEB9FE1A85EC53ull;
}

// GX blend factors. The source alpha is the TEV alpha, which with dual-source
// blending comes from the second shader output (the first one carries the alpha to
// store). Without EFB alpha the destination alpha reads as one.
struct BlendFactors {
    bool no_alpha, dual_source;

    VkBlendFactor src_alpha(bool inverse) const {
        if (dual_source) return inverse ? VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA : VK_BLEND_FACTOR_SRC1_ALPHA;
        return inverse ? VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA : VK_BLEND_FACTOR_SRC_ALPHA;
    }
    VkBlendFactor dst_alpha(bool inverse) const {
        if (no_alpha) return inverse ? VK_BLEND_FACTOR_ZERO : VK_BLEND_FACTOR_ONE;
        return inverse ? VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA : VK_BLEND_FACTOR_DST_ALPHA;
    }
    // `channel_alpha`: the factor for the alpha channel, where colors become alphas.
    VkBlendFactor source(uint8_t gx, bool channel_alpha) const {
        switch (gx) {
            case 0: return VK_BLEND_FACTOR_ZERO;
            case 1: return VK_BLEND_FACTOR_ONE;
            case 2: return channel_alpha ? dst_alpha(false) : VK_BLEND_FACTOR_DST_COLOR;
            case 3: return channel_alpha ? dst_alpha(true) : VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
            case 4: return src_alpha(false);
            case 5: return src_alpha(true);
            case 6: return dst_alpha(false);
            default: return dst_alpha(true);
        }
    }
    VkBlendFactor destination(uint8_t gx, bool channel_alpha) const {
        switch (gx) {
            case 0: return VK_BLEND_FACTOR_ZERO;
            case 1: return VK_BLEND_FACTOR_ONE;
            case 2: return channel_alpha ? src_alpha(false) : VK_BLEND_FACTOR_SRC_COLOR;
            case 3: return channel_alpha ? src_alpha(true) : VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
            case 4: return src_alpha(false);
            case 5: return src_alpha(true);
            case 6: return dst_alpha(false);
            default: return dst_alpha(true);
        }
    }
};

VkSamplerAddressMode wrap_mode(uint32_t gx) {
    switch (gx) {
        case 0: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        case 2: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
        default: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    }
}

// How a copy of the depth buffer in copy format `format` is sampled (see ConvertMode).
int32_t depth_convert_mode(uint32_t format) {
    switch (format) {
        case 0:   // Z4
        case 1:   // Z8
        case 8: return kConvertRed;   // Z8 (high byte)
        case 3: return kConvertZ16;
        case 9: return kConvertGreen;  // Z8M
        case 10: return kConvertBlue;  // Z8L
        case 12: return kConvertZ16L;
        default: return kConvertNone;  // Z24X8
    }
}

// How an EFB copy in copy format `format` is sampled (see ConvertMode).
int32_t copy_convert_mode(uint32_t format, bool intensity) {
    switch (format) {
        case 0:
        case 1: return intensity ? kConvertIntensity : kConvertRed;
        case 2:
        case 3: return intensity ? kConvertIntensityAlpha : kConvertRedAlpha;
        case 4: return kConvertOpaque;
        case 7: return kConvertAlpha;
        case 8: return kConvertRed;
        case 9: return kConvertGreen;
        case 10: return kConvertBlue;
        case 11: return kConvertRG;
        case 12: return kConvertGB;
        default: return kConvertNone;  // RGB5A3, RGBA8
    }
}

}  // namespace

size_t VkRenderer::TextureKeyHash::operator()(const TextureKey& k) const {
    return hash_bytes(reinterpret_cast<const uint8_t*>(&k), sizeof k);
}

VkRenderer::VkRenderer(VkHost& host, Memory& mem, uint32_t scale, const RenderOptions& options)
    : host_(host), mem_(mem), scale_(std::clamp(scale, 1u, 4u)), options_(options) {}

VkRenderer::~VkRenderer() {
    if (device_ == VK_NULL_HANDLE) return;
    vkDeviceWaitIdle(device_);
    for (Recording& r : recordings_) {
        for (Buffer& b : r.vertex_chunks) destroy(b);
        for (Image& i : r.keepalive) destroy(i);
    }
    for (Frame& f : frames_) {
        for (Buffer& b : f.retired_buffers) destroy(b);
        for (Image& i : f.retired_images) destroy(i);
        destroy(f.vertices);
        destroy(f.uniforms);
        destroy(f.staging);
        for (VkDescriptorPool p : f.pools) vkDestroyDescriptorPool(device_, p, nullptr);
        if (f.fence) vkDestroyFence(device_, f.fence, nullptr);
    }
    for (auto& [key, texture] : textures_) destroy(texture.image);
    for (auto& [address, copy] : efb_copies_) destroy(copy.image);
    for (auto& [key, p] : pipelines_) vkDestroyPipeline(device_, p, nullptr);
    for (auto& [key, s] : samplers_) vkDestroySampler(device_, s, nullptr);
    if (default_sampler_) vkDestroySampler(device_, default_sampler_, nullptr);
    for (auto& [key, copy] : replay_copies_) destroy(copy.image);
    for (StartSnapshot& snapshot : starts_) {
        destroy(snapshot.color);
        destroy(snapshot.depth);
    }
    destroy(readback_image_);
    destroy(readback_buffer_);
    for (Efb* efb : {&efb_, &replay_efb_}) {
        destroy(efb->color);
        destroy(efb->spare);
        destroy(efb->depth);
        for (VkFramebuffer framebuffer : {efb->framebuffer, efb->spare_framebuffer}) {
            if (framebuffer) vkDestroyFramebuffer(device_, framebuffer, nullptr);
        }
    }
    destroy(display_);
    destroy(dummy_);
    if (render_pass_) vkDestroyRenderPass(device_, render_pass_, nullptr);
    for (VkPipeline pipeline : {copy_pipeline_, copy_sample_pipeline_, fill_pipelines_[0], fill_pipelines_[1]}) {
        if (pipeline) vkDestroyPipeline(device_, pipeline, nullptr);
    }
    if (copy_layout_) vkDestroyPipelineLayout(device_, copy_layout_, nullptr);
    if (copy_set_layout_) vkDestroyDescriptorSetLayout(device_, copy_set_layout_, nullptr);
    if (copy_pool_) vkDestroyDescriptorPool(device_, copy_pool_, nullptr);
    for (VkRenderPass pass : {copy_pass_, copy_sample_pass_}) {
        if (pass) vkDestroyRenderPass(device_, pass, nullptr);
    }
    for (VkShaderModule module : {vertex_shader_, fragment_shaders_[0][0], fragment_shaders_[0][1],
                                  fragment_shaders_[1][0], fragment_shaders_[1][1], copy_vertex_shader_,
                                  copy_fragment_shader_, copy_sample_shader_, fill_shader_}) {
        if (module) vkDestroyShaderModule(device_, module, nullptr);
    }
    if (pipeline_layout_) vkDestroyPipelineLayout(device_, pipeline_layout_, nullptr);
    if (uniform_layout_) vkDestroyDescriptorSetLayout(device_, uniform_layout_, nullptr);
    if (texture_layout_) vkDestroyDescriptorSetLayout(device_, texture_layout_, nullptr);
    if (uniform_pool_) vkDestroyDescriptorPool(device_, uniform_pool_, nullptr);
    if (pool_) vkDestroyCommandPool(device_, pool_, nullptr);
}

uint32_t VkRenderer::memory_type(uint32_t type_bits, VkMemoryPropertyFlags flags) const {
    for (uint32_t i = 0; i < memory_properties_.memoryTypeCount; ++i) {
        if ((type_bits & (1u << i)) && (memory_properties_.memoryTypes[i].propertyFlags & flags) == flags) return i;
    }
    return UINT32_MAX;
}

bool VkRenderer::create_buffer(VkDeviceSize size, VkBufferUsageFlags usage, Buffer& out, std::string* error) {
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = size;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (!check(vkCreateBuffer(device_, &info, nullptr, &out.buffer), "vkCreateBuffer", error)) return false;
    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(device_, out.buffer, &requirements);
    VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    alloc.allocationSize = requirements.size;
    alloc.memoryTypeIndex =
        memory_type(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (alloc.memoryTypeIndex == UINT32_MAX) {
        if (error) *error = "no host-visible memory type";
        return false;
    }
    if (!check(vkAllocateMemory(device_, &alloc, nullptr, &out.memory), "vkAllocateMemory", error)) return false;
    vkBindBufferMemory(device_, out.buffer, out.memory, 0);
    void* mapped = nullptr;
    if (!check(vkMapMemory(device_, out.memory, 0, size, 0, &mapped), "vkMapMemory", error)) return false;
    out.mapped = static_cast<uint8_t*>(mapped);
    out.size = size;
    return true;
}

bool VkRenderer::create_image(uint32_t width, uint32_t height, uint32_t levels, VkFormat format,
                              VkImageUsageFlags usage, VkImageAspectFlags aspect, Image& out, std::string* error,
                              VkSampleCountFlagBits samples) {
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = {width, height, 1};
    info.mipLevels = levels;
    info.arrayLayers = 1;
    info.samples = samples;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (!check(vkCreateImage(device_, &info, nullptr, &out.image), "vkCreateImage", error)) return false;
    VkMemoryRequirements requirements;
    vkGetImageMemoryRequirements(device_, out.image, &requirements);
    VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    alloc.allocationSize = requirements.size;
    alloc.memoryTypeIndex = memory_type(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (alloc.memoryTypeIndex == UINT32_MAX) alloc.memoryTypeIndex = memory_type(requirements.memoryTypeBits, 0);
    if (!check(vkAllocateMemory(device_, &alloc, nullptr, &out.memory), "vkAllocateMemory", error)) return false;
    vkBindImageMemory(device_, out.image, out.memory, 0);
    out.width = width;
    out.height = height;
    out.levels = levels;
    out.samples = samples;
    // Transfer-only images (the display copy) cannot have a view.
    constexpr VkImageUsageFlags kViewable = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                            VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if (!(usage & kViewable)) return true;
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = out.image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = format;
    view.subresourceRange = {aspect, 0, levels, 0, 1};
    return check(vkCreateImageView(device_, &view, nullptr, &out.view), "vkCreateImageView", error);
}

void VkRenderer::destroy(Buffer& b) {
    if (b.memory) vkFreeMemory(device_, b.memory, nullptr);  // unmaps implicitly
    if (b.buffer) vkDestroyBuffer(device_, b.buffer, nullptr);
    b = {};
}

void VkRenderer::destroy(Image& i) {
    if (i.framebuffer) vkDestroyFramebuffer(device_, i.framebuffer, nullptr);
    if (i.view) vkDestroyImageView(device_, i.view, nullptr);
    if (i.image) vkDestroyImage(device_, i.image, nullptr);
    if (i.memory) vkFreeMemory(device_, i.memory, nullptr);
    i = {};
}

void VkRenderer::transition(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect, VkImageLayout from,
                            VkImageLayout to, VkAccessFlags src_access, VkAccessFlags dst_access,
                            VkPipelineStageFlags src_stage, VkPipelineStageFlags dst_stage, uint32_t levels) {
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {aspect, 0, levels, 0, 1};
    barrier.oldLayout = from;
    barrier.newLayout = to;
    barrier.srcAccessMask = src_access;
    barrier.dstAccessMask = dst_access;
    vkCmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 0, nullptr, 0, nullptr, 1, &barrier);
}

bool VkRenderer::create_pipeline_layout(std::string* error) {
    // Binding 0: the TEV uniforms; binding 1: the motion corrections of interpolated frames.
    const VkDescriptorSetLayoutBinding uniforms[2] = {
        {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},
    };
    VkDescriptorSetLayoutCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    info.bindingCount = 2;
    info.pBindings = uniforms;
    if (!check(vkCreateDescriptorSetLayout(device_, &info, nullptr, &uniform_layout_), "uniform set layout", error)) {
        return false;
    }
    VkDescriptorSetLayoutBinding textures{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8,
                                          VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    info.bindingCount = 1;
    info.pBindings = &textures;
    if (!check(vkCreateDescriptorSetLayout(device_, &info, nullptr, &texture_layout_), "texture set layout", error)) {
        return false;
    }
    const VkDescriptorSetLayout layouts[] = {uniform_layout_, texture_layout_};
    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout.setLayoutCount = 2;
    layout.pSetLayouts = layouts;
    return check(vkCreatePipelineLayout(device_, &layout, nullptr, &pipeline_layout_), "vkCreatePipelineLayout", error);
}

bool VkRenderer::create_copy_pipeline(std::string* error) {
    const VkDescriptorSetLayoutBinding bindings[2] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
    };
    VkDescriptorSetLayoutCreateInfo set_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    set_info.bindingCount = 2;
    set_info.pBindings = bindings;
    if (!check(vkCreateDescriptorSetLayout(device_, &set_info, nullptr, &copy_set_layout_), "copy set layout",
               error)) {
        return false;
    }
    const VkPushConstantRange push{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(CopyParams)};
    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &copy_set_layout_;
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &push;
    if (!check(vkCreatePipelineLayout(device_, &layout, nullptr, &copy_layout_), "copy pipeline layout", error)) {
        return false;
    }

    // Two sets (color and spare color) per EFB (see create_efb()).
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8};
    VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool.maxSets = 4;
    pool.poolSizeCount = 1;
    pool.pPoolSizes = &size;
    if (!check(vkCreateDescriptorPool(device_, &pool, nullptr, &copy_pool_), "copy descriptor pool", error)) {
        return false;
    }
    constexpr VkColorComponentFlags kRgb =
        VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
    return create_copy_pass(VK_SAMPLE_COUNT_1_BIT, copy_fragment_shader_, &copy_pass_, &copy_pipeline_, error) &&
           (samples_ == VK_SAMPLE_COUNT_1_BIT ||
            create_copy_pass(samples_, copy_sample_shader_, &copy_sample_pass_, &copy_sample_pipeline_, error)) &&
           create_screen_pipeline(render_pass_, samples_, fill_shader_, kRgb, &fill_pipelines_[0], error) &&
           create_screen_pipeline(render_pass_, samples_, fill_shader_, VK_COLOR_COMPONENT_A_BIT, &fill_pipelines_[1],
                                  error);
}

bool VkRenderer::create_copy_pass(VkSampleCountFlagBits samples, VkShaderModule fragment, VkRenderPass* pass,
                                  VkPipeline* pipeline, std::string* error) {
    // The copy target is written whole (DONT_CARE) and stays a color attachment;
    // run_copy() moves it in and out of that layout.
    VkAttachmentDescription attachment{};
    attachment.format = kColorFormat;
    attachment.samples = samples;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = attachment.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    VkAttachmentReference color_ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color_ref;
    VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rp.attachmentCount = 1;
    rp.pAttachments = &attachment;
    rp.subpassCount = 1;
    rp.pSubpasses = &subpass;
    if (!check(vkCreateRenderPass(device_, &rp, nullptr, pass), "copy render pass", error)) return false;
    return create_screen_pipeline(*pass, samples, fragment, 0xF, pipeline, error);
}

bool VkRenderer::create_screen_pipeline(VkRenderPass pass, VkSampleCountFlagBits samples, VkShaderModule fragment,
                                        VkColorComponentFlags write_mask, VkPipeline* pipeline, std::string* error) {
    VkPipelineShaderStageCreateInfo stages[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
                                                 {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = copy_vertex_shader_;
    stages[0].pName = "main";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragment;
    stages[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = samples;
    VkPipelineColorBlendAttachmentState blend{};
    blend.colorWriteMask = write_mask;
    // No depth test or write (the EFB render pass has a depth attachment).
    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendStateCreateInfo color_blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    color_blend.attachmentCount = 1;
    color_blend.pAttachments = &blend;
    const VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dynamic_states;
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &input;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pDepthStencilState = &depth;
    info.pColorBlendState = &color_blend;
    info.pDynamicState = &dynamic;
    info.layout = copy_layout_;
    info.renderPass = pass;
    return check(vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &info, nullptr, pipeline), "copy pipeline",
                 error);
}

bool VkRenderer::create_framebuffer(Image& image, std::string* error) {
    VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fb.renderPass = image.samples == VK_SAMPLE_COUNT_1_BIT ? copy_pass_ : copy_sample_pass_;
    fb.attachmentCount = 1;
    fb.pAttachments = &image.view;
    fb.width = image.width;
    fb.height = image.height;
    fb.layers = 1;
    return check(vkCreateFramebuffer(device_, &fb, nullptr, &image.framebuffer), "vkCreateFramebuffer", error);
}

bool VkRenderer::create_efb(Efb& efb, std::string* error) {
    // The copy shader samples the color and depth, and rewrites render a color through it.
    // With MSAA all three are multisampled: copies resolve them as they read them.
    const VkImageUsageFlags transfer = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!create_image(efb_width(), efb_height(), 1, kDepthFormat,
                      VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | transfer,
                      VK_IMAGE_ASPECT_DEPTH_BIT, efb.depth, error, samples_)) {
        return false;
    }
    Image* colors[] = {&efb.color, &efb.spare};
    VkFramebuffer* framebuffers[] = {&efb.framebuffer, &efb.spare_framebuffer};
    VkDescriptorSet* copy_sets[] = {&efb.copy_set, &efb.spare_copy_set};
    for (int c = 0; c < 2; ++c) {
        Image& color = *colors[c];
        if (!create_image(efb_width(), efb_height(), 1, kColorFormat,
                          VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | transfer,
                          VK_IMAGE_ASPECT_COLOR_BIT, color, error, samples_) ||
            !create_framebuffer(color, error)) {
            return false;
        }
        const VkImageView views[] = {color.view, efb.depth.view};
        VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fb.renderPass = render_pass_;
        fb.attachmentCount = 2;
        fb.pAttachments = views;
        fb.width = efb_width();
        fb.height = efb_height();
        fb.layers = 1;
        if (!check(vkCreateFramebuffer(device_, &fb, nullptr, framebuffers[c]), "vkCreateFramebuffer", error)) {
            return false;
        }

        VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        alloc.descriptorPool = copy_pool_;
        alloc.descriptorSetCount = 1;
        alloc.pSetLayouts = &copy_set_layout_;
        if (!check(vkAllocateDescriptorSets(device_, &alloc, copy_sets[c]), "copy descriptor set", error)) {
            return false;
        }
        const VkDescriptorImageInfo images[2] = {
            {default_sampler_, color.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {default_sampler_, efb.depth.view, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL},
        };
        VkWriteDescriptorSet writes[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET},
                                          {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
        for (uint32_t i = 0; i < 2; ++i) {
            writes[i].dstSet = *copy_sets[c];
            writes[i].dstBinding = i;
            writes[i].descriptorCount = 1;
            writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[i].pImageInfo = &images[i];
        }
        vkUpdateDescriptorSets(device_, 2, writes, 0, nullptr);
    }
    return true;
}

bool VkRenderer::init(std::string* error) {
    device_ = host_.device();
    if (device_ == VK_NULL_HANDLE) {
        if (error) *error = "the Vulkan host is not initialized";
        return false;
    }
    vkGetPhysicalDeviceMemoryProperties(host_.physical_device(), &memory_properties_);
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(host_.physical_device(), &properties);
    uniform_alignment_ = std::max<VkDeviceSize>(properties.limits.minUniformBufferOffsetAlignment, 16);
    motion_bytes_ = (sizeof(MotionBlock) + uniform_alignment_ - 1) & ~(uniform_alignment_ - 1);
    max_lod_bias_ = properties.limits.maxSamplerLodBias;
    const VkPhysicalDeviceLimits& limits = properties.limits;
    if (host_.sampler_anisotropy()) {
        anisotropy_ = std::clamp(static_cast<float>(options_.anisotropy), 1.0f, limits.maxSamplerAnisotropy);
    }
    // MSAA needs multisampled EFB images the copy shader can read, and per-sample
    // shading to rewrite them in place.
    const VkSampleCountFlags sample_counts =
        limits.framebufferColorSampleCounts & limits.framebufferDepthSampleCounts &
        limits.sampledImageColorSampleCounts & limits.sampledImageDepthSampleCounts;
    if (host_.sample_rate_shading()) {
        for (uint32_t n = options_.msaa >= 4 ? 4 : options_.msaa >= 2 ? 2 : 1; n > 1; n /= 2) {
            if (sample_counts & n) {
                samples_ = static_cast<VkSampleCountFlagBits>(n);
                break;
            }
        }
    }

    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool_info.queueFamilyIndex = host_.queue_family();
    if (!check(vkCreateCommandPool(device_, &pool_info, nullptr, &pool_), "vkCreateCommandPool", error)) return false;

    // The display copy is rendered by the copy shader.
    const VkImageUsageFlags transfer = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!create_image(efb_width(), kDisplayMaxHeight * scale_, 1, kColorFormat,
                      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | transfer, VK_IMAGE_ASPECT_COLOR_BIT, display_, error) ||
        !create_image(1, 1, 1, kColorFormat, VK_IMAGE_USAGE_SAMPLED_BIT | transfer, VK_IMAGE_ASPECT_COLOR_BIT, dummy_,
                      error)) {
        return false;
    }

    // The EFB keeps its contents between render pass instances: load and store everything.
    VkAttachmentDescription attachments[2] = {};
    attachments[0].format = kColorFormat;
    attachments[0].samples = samples_;
    attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[0].initialLayout = attachments[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    attachments[1] = attachments[0];
    attachments[1].format = kDepthFormat;
    attachments[1].initialLayout = attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    VkAttachmentReference color_ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference depth_ref{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color_ref;
    subpass.pDepthStencilAttachment = &depth_ref;
    // Order attachment accesses against the barriers and copies recorded around each
    // render pass instance (EFB copies, clears, readbacks).
    constexpr VkPipelineStageFlags kAttachmentStages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                                       VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                                                       VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    constexpr VkAccessFlags kAttachmentAccess =
        VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    const VkSubpassDependency dependencies[2] = {
        {VK_SUBPASS_EXTERNAL, 0, kAttachmentStages, kAttachmentStages, kAttachmentAccess, kAttachmentAccess, 0},
        {0, VK_SUBPASS_EXTERNAL, kAttachmentStages, kAttachmentStages, kAttachmentAccess, kAttachmentAccess, 0},
    };
    VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rp.attachmentCount = 2;
    rp.pAttachments = attachments;
    rp.subpassCount = 1;
    rp.pSubpasses = &subpass;
    rp.dependencyCount = 2;
    rp.pDependencies = dependencies;
    if (!check(vkCreateRenderPass(device_, &rp, nullptr, &render_pass_), "vkCreateRenderPass", error)) return false;

    const char* dual = host_.dual_source_blend() ? "DUAL_SOURCE" : "SINGLE_SOURCE";
    auto create_module = [&](const char* source, ShaderStage stage, const char* name,
                             std::initializer_list<const char*> defines, VkShaderModule* module) {
        const std::vector<uint32_t> spirv = compile_glsl(source, stage, name, error, defines);
        if (spirv.empty()) return false;
        VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        info.codeSize = spirv.size() * sizeof(uint32_t);
        info.pCode = spirv.data();
        return check(vkCreateShaderModule(device_, &info, nullptr, module), "vkCreateShaderModule", error);
    };
    const char* tev = fragment_shader_source();
    if (!create_module(vertex_shader_source(), ShaderStage::Vertex, "gx.vert", {}, &vertex_shader_) ||
        !create_module(tev, ShaderStage::Fragment, "gx_tev.frag", {dual}, &fragment_shaders_[0][0]) ||
        !create_module(tev, ShaderStage::Fragment, "gx_tev_atest.frag", {dual, "ALPHA_TEST"},
                       &fragment_shaders_[0][1]) ||
        !create_module(tev, ShaderStage::Fragment, "gx_tev_ztex.frag", {dual, "ZTEX"}, &fragment_shaders_[1][0]) ||
        !create_module(tev, ShaderStage::Fragment, "gx_tev_ztex_atest.frag", {dual, "ZTEX", "ALPHA_TEST"},
                       &fragment_shaders_[1][1]) ||
        !create_module(copy_vertex_shader_source(), ShaderStage::Vertex, "gx_copy.vert", {}, &copy_vertex_shader_) ||
        !create_module(copy_fragment_shader_source(), ShaderStage::Fragment, "gx_copy.frag",
                       {samples_ == VK_SAMPLE_COUNT_1_BIT ? "SINGLE_SAMPLE" : "MSAA"}, &copy_fragment_shader_) ||
        (samples_ != VK_SAMPLE_COUNT_1_BIT &&
         !create_module(copy_fragment_shader_source(), ShaderStage::Fragment, "gx_copy_sample.frag",
                        {"MSAA", "PER_SAMPLE"}, &copy_sample_shader_)) ||
        !create_module(fill_fragment_shader_source(), ShaderStage::Fragment, "gx_fill.frag", {}, &fill_shader_)) {
        return false;
    }
    if (!create_pipeline_layout(error)) return false;
    // Nearest, clamped, single level: the sampler of the dummy texture and the fallback
    // for any sampler that cannot be created.
    VkSamplerCreateInfo default_sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    default_sampler.addressModeU = default_sampler.addressModeV = default_sampler.addressModeW =
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (!check(vkCreateSampler(device_, &default_sampler, nullptr, &default_sampler_), "vkCreateSampler", error) ||
        !create_copy_pipeline(error) || !create_framebuffer(display_, error) || !create_efb(efb_, error) ||
        !create_efb(replay_efb_, error)) {
        return false;
    }

    VkDescriptorPoolSize uniform_size{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
                                      2 * static_cast<uint32_t>(frames_.size())};
    VkDescriptorPoolCreateInfo uniform_pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    uniform_pool.maxSets = static_cast<uint32_t>(frames_.size());
    uniform_pool.poolSizeCount = 1;
    uniform_pool.pPoolSizes = &uniform_size;
    if (!check(vkCreateDescriptorPool(device_, &uniform_pool, nullptr, &uniform_pool_), "uniform pool", error)) {
        return false;
    }

    for (Frame& f : frames_) {
        VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        alloc.commandPool = pool_;
        alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        alloc.commandBufferCount = 1;
        VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        if (!check(vkAllocateCommandBuffers(device_, &alloc, &f.upload), "vkAllocateCommandBuffers", error) ||
            !check(vkAllocateCommandBuffers(device_, &alloc, &f.draw), "vkAllocateCommandBuffers", error) ||
            !check(vkCreateFence(device_, &fence, nullptr, &f.fence), "vkCreateFence", error) ||
            !create_buffer(kVertexBytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, f.vertices, error) ||
            !create_buffer(kUniformBytes, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, f.uniforms, error) ||
            !create_buffer(kStagingBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, f.staging, error)) {
            return false;
        }
        VkDescriptorSetAllocateInfo set_alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        set_alloc.descriptorPool = uniform_pool_;
        set_alloc.descriptorSetCount = 1;
        set_alloc.pSetLayouts = &uniform_layout_;
        if (!check(vkAllocateDescriptorSets(device_, &set_alloc, &f.uniform_set), "uniform set", error)) return false;
        const VkDescriptorBufferInfo buffers[2] = {{f.uniforms.buffer, 0, sizeof(DrawUniforms)},
                                                   {f.uniforms.buffer, 0, sizeof(MotionBlock)}};
        VkWriteDescriptorSet writes[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET},
                                          {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
        for (uint32_t i = 0; i < 2; ++i) {
            writes[i].dstSet = f.uniform_set;
            writes[i].dstBinding = i;
            writes[i].descriptorCount = 1;
            writes[i].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
            writes[i].pBufferInfo = &buffers[i];
        }
        vkUpdateDescriptorSets(device_, 2, writes, 0, nullptr);
    }

    // Initial contents: black EFB with far depth, black display, white dummy texture.
    VkCommandBuffer cmd = frames_[0].draw;
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &begin);
    const VkImageSubresourceRange color_range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    const VkImageSubresourceRange depth_range{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    for (Image* image : {&efb_.color, &replay_efb_.color, &display_, &dummy_}) {
        transition(cmd, image->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        const VkClearColorValue value{{image == &dummy_ ? 1.0f : 0.0f, image == &dummy_ ? 1.0f : 0.0f,
                                       image == &dummy_ ? 1.0f : 0.0f, 1.0f}};
        vkCmdClearColorImage(cmd, image->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &value, 1, &color_range);
    }
    const VkClearDepthStencilValue far_depth{1.0f, 0};
    const VkAccessFlags written = VK_ACCESS_TRANSFER_WRITE_BIT;
    for (Efb* efb : {&efb_, &replay_efb_}) {
        transition(cmd, efb->depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        vkCmdClearDepthStencilImage(cmd, efb->depth.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &far_depth, 1,
                                    &depth_range);
        transition(cmd, efb->color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, written,
                   VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                   VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
        transition(cmd, efb->depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, written,
                   VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                   VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT);
    }
    transition(cmd, display_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, written, VK_ACCESS_TRANSFER_READ_BIT,
               VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    transition(cmd, dummy_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, written, VK_ACCESS_SHADER_READ_BIT,
               VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    vkEndCommandBuffer(cmd);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    if (!check(vkQueueSubmit(host_.queue(), 1, &submit, VK_NULL_HANDLE), "vkQueueSubmit", error)) return false;
    vkQueueWaitIdle(host_.queue());

    initialized_ = true;
    begin_frame();
    return true;
}

void VkRenderer::begin_frame() {
    Frame& f = frames_[frame_index_];
    if (f.pending) {
        vkWaitForFences(device_, 1, &f.fence, VK_TRUE, UINT64_MAX);
        f.pending = false;
    }
    vkResetFences(device_, 1, &f.fence);
    for (Buffer& b : f.retired_buffers) destroy(b);
    for (Image& i : f.retired_images) destroy(i);
    f.retired_buffers.clear();
    f.retired_images.clear();
    for (VkDescriptorPool p : f.pools) vkResetDescriptorPool(device_, p, 0);
    f.pool_index = 0;
    f.texture_sets.clear();
    f.vertex_used = f.staging_used = 0;
    // Draws without motion bind this disabled block at offset 0.
    std::memset(f.uniforms.mapped, 0, sizeof(MotionBlock));
    f.uniform_used = motion_bytes_;

    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkResetCommandBuffer(f.upload, 0);
    vkResetCommandBuffer(f.draw, 0);
    vkBeginCommandBuffer(f.upload, &begin);
    vkBeginCommandBuffer(f.draw, &begin);
    bound_pipeline_ = VK_NULL_HANDLE;
    bound_textures_ = VK_NULL_HANDLE;
    last_uniform_offset_ = VK_WHOLE_SIZE;
}

void VkRenderer::wait_for_submission(uint64_t serial) {
    for (Frame& f : frames_) {
        if (f.pending && f.serial <= serial) vkWaitForFences(device_, 1, &f.fence, VK_TRUE, UINT64_MAX);
    }
}

void VkRenderer::flush() {
    if (!initialized_) return;
    end_render_pass();
    Frame& f = frames_[frame_index_];
    vkEndCommandBuffer(f.upload);
    vkEndCommandBuffer(f.draw);
    const VkCommandBuffer buffers[] = {f.upload, f.draw};
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 2;
    submit.pCommandBuffers = buffers;
    if (vkQueueSubmit(host_.queue(), 1, &submit, f.fence) != VK_SUCCESS) {
        std::fprintf(stderr, "[gx] vkQueueSubmit failed; waiting for the device\n");
        vkDeviceWaitIdle(device_);
    } else {
        f.pending = true;
    }
    f.serial = ++submissions_;
    recordings_[recording_].read_serial = f.serial;
    if (replaying_) recordings_[(recording_ + kRecordingSlots - 1) % kRecordingSlots].read_serial = f.serial;
    if (replaying_) {
        replay_slot_ = frame_index_;
        replay_serial_ = f.serial;
    }
    ++stats_.submits;
    frame_index_ = (frame_index_ + 1) % frames_.size();
    begin_frame();
    // Replays sample no new textures: they neither age nor evict them.
    if (replaying_) return;
    ++frame_counter_;

    if (frame_counter_ % 64 == 0) {
        auto evict = [this](auto& cache, auto can_evict) {
            for (auto it = cache.begin(); it != cache.end();) {
                if (frame_counter_ - it->second.used_frame > kTextureLifetime && can_evict(it->first, it->second)) {
                    retire(it->second.image);
                    it = cache.erase(it);
                } else {
                    ++it;
                }
            }
        };
        const auto always = [](const auto&, const auto&) { return true; };
        evict(textures_, always);
        evict(replay_copies_, always);
        evict(efb_copies_, [this](uint32_t address, EfbCopy& copy) {
            // While the marker survives, only the GPU has the pixels. Written-back
            // copies can be decoded again, so skip hashing their texels here.
            return copy.written_back || !copy_intact(copy, address);
        });
    }
}

void VkRenderer::ensure_render_pass() {
    if (in_render_pass_) return;
    Frame& f = frames_[frame_index_];
    VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    begin.renderPass = render_pass_;
    begin.framebuffer = target_->framebuffer;
    begin.renderArea = {{0, 0}, {efb_width(), efb_height()}};
    vkCmdBeginRenderPass(f.draw, &begin, VK_SUBPASS_CONTENTS_INLINE);
    // Clip space maps the whole (scaled) EFB, so GX coordinates scale with it.
    const VkViewport viewport{0, 0, static_cast<float>(efb_width()), static_cast<float>(efb_height()), 0.0f, 1.0f};
    vkCmdSetViewport(f.draw, 0, 1, &viewport);
    in_render_pass_ = true;
    // EFB copies between render pass instances bind their own pipeline, set and scissor.
    bound_pipeline_ = VK_NULL_HANDLE;
    bound_textures_ = VK_NULL_HANDLE;
    bound_vertices_ = VK_NULL_HANDLE;
    uniforms_bound_ = false;
    bound_scissor_ = {{-1, -1}, {0, 0}};  // no scissor a draw can have
}

void VkRenderer::end_render_pass() {
    submit_draw();
    if (!in_render_pass_) return;
    vkCmdEndRenderPass(frames_[frame_index_].draw);
    in_render_pass_ = false;
}

VkPipeline VkRenderer::pipeline(const PipelineState& state) {
    if (auto it = pipelines_.find(state); it != pipelines_.end()) return it->second;

    VkPipelineShaderStageCreateInfo stages[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
                                                 {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertex_shader_;
    stages[0].pName = "main";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragment_shaders_[state.ztex][state.alpha_test];
    stages[1].pName = "main";

    VkVertexInputBindingDescription binding{0, sizeof(OutputVertex), VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription attributes[12];
    attributes[0] = {0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(OutputVertex, position)};
    attributes[1] = {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(OutputVertex, color)};
    attributes[2] = {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(OutputVertex, color) + 16};
    for (uint32_t i = 0; i < 8; ++i) {
        attributes[3 + i] = {3 + i, 0, VK_FORMAT_R32G32B32_SFLOAT,
                             static_cast<uint32_t>(offsetof(OutputVertex, tex) + 12 * i)};
    }
    attributes[11] = {11, 0, VK_FORMAT_R32_UINT, offsetof(OutputVertex, matrix)};
    VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    input.vertexBindingDescriptionCount = 1;
    input.pVertexBindingDescriptions = &binding;
    input.vertexAttributeDescriptionCount = 12;
    input.pVertexAttributeDescriptions = attributes;
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = state.cull == 1 ? VK_CULL_MODE_BACK_BIT : state.cull == 2 ? VK_CULL_MODE_FRONT_BIT : 0;
    raster.frontFace = kFrontFace;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = samples_;
    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depth.depthTestEnable = state.depth_test;
    depth.depthWriteEnable = state.depth_write;
    depth.depthCompareOp = static_cast<VkCompareOp>(state.depth_func);
    VkPipelineColorBlendAttachmentState blend{};
    VkPipelineColorBlendStateCreateInfo color_blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    const BlendFactors factors{state.no_alpha != 0, host_.dual_source_blend()};
    blend.blendEnable = state.blend_enable;
    blend.srcColorBlendFactor = factors.source(state.src_factor, false);
    blend.dstColorBlendFactor = factors.destination(state.dst_factor, false);
    blend.colorBlendOp = blend.alphaBlendOp = state.subtract ? VK_BLEND_OP_REVERSE_SUBTRACT : VK_BLEND_OP_ADD;
    if (factors.dual_source && (state.no_alpha || state.constant_alpha)) {
        // The stored alpha is the shader's (one, or the GXSetDstAlpha constant), not a blend.
        blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        blend.alphaBlendOp = VK_BLEND_OP_ADD;
    } else {
        blend.srcAlphaBlendFactor = factors.source(state.src_factor, true);
        blend.dstAlphaBlendFactor = factors.destination(state.dst_factor, true);
    }
    blend.colorWriteMask = state.write_mask;
    if (state.logic_enable && !state.blend_enable) {
        if (host_.logic_op()) {
            color_blend.logicOpEnable = VK_TRUE;
            color_blend.logicOp = static_cast<VkLogicOp>(state.logic_op);  // same order as GX
        } else if (state.logic_op == 0) {  // clear, without logic operations: blend to zero
            blend.blendEnable = VK_TRUE;
            blend.srcColorBlendFactor = blend.dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
            blend.srcAlphaBlendFactor = blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        }
    }
    color_blend.attachmentCount = 1;
    color_blend.pAttachments = &blend;
    const VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dynamic_states;

    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &input;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pDepthStencilState = &depth;
    info.pColorBlendState = &color_blend;
    info.pDynamicState = &dynamic;
    info.layout = pipeline_layout_;
    info.renderPass = render_pass_;
    VkPipeline created = VK_NULL_HANDLE;
    const VkResult result = vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &info, nullptr, &created);
    if (result != VK_SUCCESS || created == VK_NULL_HANDLE) {
        // Not cached: the draw is skipped and a later one may succeed.
        if (!pipeline_failure_reported_) {
            std::fprintf(stderr, "[gx] vkCreateGraphicsPipelines failed (VkResult %d)\n", result);
            pipeline_failure_reported_ = true;
        }
        return VK_NULL_HANDLE;
    }
    ++stats_.pipelines;
    pipelines_.emplace(state, created);
    return created;
}

VkSampler VkRenderer::sampler(uint32_t mode0, uint32_t mode1, uint32_t levels) {
    // Key on the parameters that reach the sampler: wrap modes, filters and LOD bias
    // (mode0 bits 0-7 and 9-16) and the LOD range. A single-level texture only uses
    // the wrap modes, the magnification filter and whether minification is linear.
    if (levels <= 1) {
        levels = 1;
        mode0 = (mode0 & 0x1F) | (bits(mode0, 5, 3) >= 4 ? 4u << 5 : 0);
        mode1 = 0;
    } else {
        mode0 &= 0x1FEFF;
        mode1 &= 0xFFFF;
    }
    const uint64_t key = uint64_t{mode0} | uint64_t{mode1} << 24 | uint64_t{levels} << 40;
    if (auto it = samplers_.find(key); it != samplers_.end()) return it->second;
    const uint32_t min_filter = bits(mode0, 5, 3);
    VkSamplerCreateInfo info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    info.magFilter = bits(mode0, 4, 1) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    info.minFilter = min_filter >= 4 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    info.mipmapMode = (min_filter & 3) == 2 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = wrap_mode(bits(mode0, 0, 2));
    info.addressModeV = wrap_mode(bits(mode0, 2, 2));
    info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.mipLodBias = std::clamp(static_cast<float>(static_cast<int8_t>(bits(mode0, 9, 8))) / 32.0f, -max_lod_bias_,
                                 max_lod_bias_);
    info.minLod = std::min(static_cast<float>(bits(mode1, 0, 8)) / 16.0f, static_cast<float>(levels - 1));
    info.maxLod = std::min(static_cast<float>(bits(mode1, 8, 8)) / 16.0f, static_cast<float>(levels - 1));
    if ((min_filter & 3) == 0) info.maxLod = 0.0f;  // no mipmapping
    info.maxLod = std::max(info.maxLod, info.minLod);
    if (anisotropy_ > 1.0f && info.minFilter == VK_FILTER_LINEAR && info.maxLod > 0.0f) {
        info.anisotropyEnable = VK_TRUE;
        info.maxAnisotropy = anisotropy_;
    }
    VkSampler created = VK_NULL_HANDLE;
    if (vkCreateSampler(device_, &info, nullptr, &created) != VK_SUCCESS || created == VK_NULL_HANDLE) {
        return default_sampler_;
    }
    samplers_.emplace(key, created);
    return created;
}

uint8_t* VkRenderer::stage(VkDeviceSize size, VkBuffer* buffer, VkDeviceSize* offset) {
    Frame& f = frames_[frame_index_];
    const VkDeviceSize aligned = (f.staging_used + 15) & ~VkDeviceSize{15};
    if (aligned + size <= f.staging.size) {
        f.staging_used = aligned + size;
        *buffer = f.staging.buffer;
        *offset = aligned;
        return f.staging.mapped + aligned;
    }
    Buffer extra;
    if (!create_buffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, extra, nullptr)) {
        destroy(extra);
        return nullptr;
    }
    f.retired_buffers.push_back(extra);
    *buffer = extra.buffer;
    *offset = 0;
    return extra.mapped;
}

bool VkRenderer::upload_texture(const TextureKey& key, const uint8_t* tlut, CachedTexture& entry) {
    VkDeviceSize decoded = 0;
    for (uint32_t level = 0; level < key.levels; ++level) {
        decoded += VkDeviceSize{std::max(key.width >> level, 1u)} * std::max(key.height >> level, 1u) * 4;
    }
    Image image;
    if (!create_image(key.width, key.height, key.levels, kColorFormat,
                      VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT, image,
                      nullptr)) {
        destroy(image);
        return false;
    }
    VkBuffer staging = VK_NULL_HANDLE;
    VkDeviceSize staging_offset = 0;
    uint8_t* out = stage(decoded, &staging, &staging_offset);
    if (out == nullptr) {
        destroy(image);
        return false;
    }

    Frame& f = frames_[frame_index_];
    transition(f.upload, image.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
               VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, key.levels);
    uint32_t source = key.address;
    VkDeviceSize offset = 0;
    std::vector<VkBufferImageCopy> regions;
    for (uint32_t level = 0; level < key.levels; ++level) {
        const uint32_t w = std::max(key.width >> level, 1u), h = std::max(key.height >> level, 1u);
        decode_texture(key.format, w, h, mem_.host(source), tlut, key.tlut_format, out + offset);
        VkBufferImageCopy region{};
        region.bufferOffset = staging_offset + offset;
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1};
        region.imageExtent = {w, h, 1};
        regions.push_back(region);
        source += texture_byte_size(key.format, w, h);
        offset += VkDeviceSize{w} * h * 4;
    }
    vkCmdCopyBufferToImage(f.upload, staging, image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                           static_cast<uint32_t>(regions.size()), regions.data());
    transition(f.upload, image.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
               VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, key.levels);

    // Earlier draws of this frame may still sample the old image.
    if (entry.image.image) retire(entry.image);
    entry.image = image;
    ++stats_.texture_decodes;
    ++stats_.texture_formats[key.format & 15];
    stats_.texture_bytes += decoded;
    return true;
}

VkRenderer::Binding VkRenderer::bind_texture(const Registers& regs, int map) {
    const uint32_t image0 = regs.bp[bp::texture_reg(bp::kTexImage0, map)];
    const uint32_t image3 = regs.bp[bp::texture_reg(bp::kTexImage3, map)];
    const uint32_t mode0 = regs.bp[bp::texture_reg(bp::kTexMode0, map)];
    const uint32_t mode1 = regs.bp[bp::texture_reg(bp::kTexMode1, map)];
    const uint32_t tlut_reg = regs.bp[bp::texture_reg(bp::kTexTlut, map)];
    const uint32_t address = (image3 & 0xFFFFFF) << 5;
    const uint32_t width = bits(image0, 0, 10) + 1, height = bits(image0, 10, 10) + 1;
    const uint32_t format = bits(image0, 20, 4);
    const Binding dummy{dummy_.view, default_sampler_, kConvertNone, width, height};

    // A texture the GPU rendered (GXCopyTex) and the guest has not overwritten since.
    if (auto it = efb_copies_.find(address); it != efb_copies_.end()) {
        EfbCopy& copy = it->second;
        if (copy.sampled_layout && copy_intact(copy, address)) {
            ++stats_.efb_copy_samples;
            copy.used_frame = frame_counter_;
            const int32_t index = replaying_ ? -1 : mark_copy_sampled(address);
            if (interpolation_ && !replaying_ && index < 0 && recordings_[recording_].valid) {
                copy.pinned_serial = recording_serial_;
            }
            return {copy.image.view, sampler(mode0, mode1, 1), copy.convert, width, height, index};
        }
        // The guest has overwritten the copy's destination: it can never be sampled again.
        // Earlier draws of this frame may still use the image.
        retire(copy.image);
        efb_copies_.erase(it);
    }
    if (!is_valid_texture_format(format)) return dummy;

    uint32_t levels = 1;
    if ((bits(mode0, 5, 3) & 3) != 0) {
        const uint32_t max_level = static_cast<uint32_t>(std::bit_width(std::max(width, height))) - 1;
        levels = std::min(bits(mode1, 8, 8) / 16, max_level) + 1;
    }
    uint32_t total = 0;
    for (uint32_t level = 0; level < levels; ++level) {
        total += texture_byte_size(format, std::max(width >> level, 1u), std::max(height >> level, 1u));
    }
    if (!Memory::is_mapped(address, total)) return dummy;

    TextureKey key{address, width, height, format, levels, 0, 0};
    const uint8_t* tlut = nullptr;
    if (is_palette_format(format)) {
        const size_t offset = size_t{bits(tlut_reg, 0, 10)} * 512;
        const size_t size = size_t{palette_entries(format)} * 2;
        if (offset + size > regs.tlut_mem.size()) return dummy;
        tlut = regs.tlut_mem.data() + offset;
        key.tlut_format = bits(tlut_reg, 10, 2);
        key.tlut_hash = hash_bytes(tlut, size);
    }

    CachedTexture& entry = textures_[key];
    entry.used_frame = frame_counter_;
    if (entry.image.image && entry.checked_frame == frame_counter_) {
        ++stats_.texture_hits;
    } else {
        const uint64_t hash = hash_bytes(mem_.host(address), total);
        if (entry.image.image && hash == entry.hash) {
            ++stats_.texture_hits;
        } else if (!upload_texture(key, tlut, entry)) {
            if (entry.image.image) retire(entry.image);
            textures_.erase(key);
            return dummy;
        }
        entry.hash = hash;
        entry.checked_frame = frame_counter_;
    }
    return {entry.image.view, sampler(mode0, mode1, levels), kConvertNone, width, height};
}

VkDescriptorSet VkRenderer::texture_set(const std::array<Binding, 8>& bindings) {
    Frame& f = frames_[frame_index_];
    uint64_t key = 0;
    for (const Binding& b : bindings) {
        key = (key ^ reinterpret_cast<uint64_t>(b.view)) * 0x100000001B3ull;
        key = (key ^ reinterpret_cast<uint64_t>(b.sampler)) * 0x100000001B3ull;
    }
    if (auto it = f.texture_sets.find(key); it != f.texture_sets.end()) return it->second;

    VkDescriptorSet set = VK_NULL_HANDLE;
    while (set == VK_NULL_HANDLE) {
        if (f.pool_index == f.pools.size()) {
            VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kSetsPerPool * 8};
            VkDescriptorPoolCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            info.maxSets = kSetsPerPool;
            info.poolSizeCount = 1;
            info.pPoolSizes = &size;
            VkDescriptorPool pool = VK_NULL_HANDLE;
            if (vkCreateDescriptorPool(device_, &info, nullptr, &pool) != VK_SUCCESS) return VK_NULL_HANDLE;
            f.pools.push_back(pool);
        }
        VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        alloc.descriptorPool = f.pools[f.pool_index];
        alloc.descriptorSetCount = 1;
        alloc.pSetLayouts = &texture_layout_;
        if (vkAllocateDescriptorSets(device_, &alloc, &set) != VK_SUCCESS) {
            set = VK_NULL_HANDLE;
            ++f.pool_index;
        }
    }
    VkDescriptorImageInfo images[8];
    for (int i = 0; i < 8; ++i) {
        images[i] = {bindings[i].sampler, bindings[i].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    }
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = set;
    write.descriptorCount = 8;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = images;
    vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
    f.texture_sets.emplace(key, set);
    return set;
}

VkRect2D VkRenderer::scaled(int32_t x, int32_t y, uint32_t w, uint32_t h) const {
    const int32_t s = static_cast<int32_t>(scale_);
    return {{x * s, y * s}, {w * scale_, h * scale_}};
}

void VkRenderer::retire(const Image& image) {
    // With interpolation the newest recorded frame may be replayed after this one ends:
    // its images live until the recording slot is reused.
    if (interpolation_) {
        recordings_[recording_].keepalive.push_back(image);
    } else {
        frames_[frame_index_].retired_images.push_back(image);
    }
}

uint8_t* VkRenderer::record_vertices(VkDeviceSize bytes, VkBuffer* buffer, VkDeviceSize* offset) {
    Recording& r = recordings_[recording_];
    if (!r.valid) return nullptr;
    if (bytes > kRecordChunkBytes) {
        r.valid = false;  // no chunk can hold it: this frame is not interpolated
        return nullptr;
    }
    if (r.chunk < r.vertex_chunks.size() && r.chunk_used + bytes > kRecordChunkBytes) {
        ++r.chunk;
        r.chunk_used = 0;
    }
    if (r.chunk == r.vertex_chunks.size()) {
        Buffer chunk;
        if (r.chunk == kMaxRecordChunks ||
            !create_buffer(kRecordChunkBytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, chunk, nullptr)) {
            destroy(chunk);
            r.valid = false;  // too much to keep: this frame is not interpolated
            return nullptr;
        }
        r.vertex_chunks.push_back(chunk);
    }
    const Buffer& chunk = r.vertex_chunks[r.chunk];
    *buffer = chunk.buffer;
    *offset = r.chunk_used;
    r.chunk_used += bytes;
    return chunk.mapped + *offset;
}

DrawMotion VkRenderer::draw_motion(const Registers& regs, const DrawCall& call, const PipelineState& state,
                                   uint32_t bound_maps, const std::array<uint8_t, 64>& slot_of,
                                   uint32_t slots) const {
    DrawMotion m;
    m.perspective = regs.xf[xf::kProjection + 6] == 0;
    m.slots = slots;
    uint64_t key = hash_bytes(reinterpret_cast<const uint8_t*>(&state), sizeof state);
    const uint32_t shape[4] = {static_cast<uint32_t>(call.primitive), static_cast<uint32_t>(call.vertices.size()),
                               m.perspective, slots};
    key = hash_bytes(reinterpret_cast<const uint8_t*>(shape), sizeof shape, key);
    for (uint32_t index = 0; index < slot_of.size(); ++index) {
        const uint32_t slot = slot_of[index];
        if (slot >= slots) continue;
        for (uint32_t i = 0; i < 12; ++i) m.matrices[slot][i] = regs.xf_float(index * 4 + i);
        const uint32_t entry[2] = {index, slot};
        key = hash_bytes(reinterpret_cast<const uint8_t*>(entry), sizeof entry, key);
    }
    for (uint32_t map = 0; map < 8; ++map) {
        if (!(bound_maps & (1u << map))) continue;
        const uint32_t texture[3] = {map, regs.bp[bp::texture_reg(bp::kTexImage0, static_cast<int>(map))],
                                     regs.bp[bp::texture_reg(bp::kTexImage3, static_cast<int>(map))]};
        key = hash_bytes(reinterpret_cast<const uint8_t*>(texture), sizeof texture, key);
    }
    for (int i = 0; i < 6; ++i) {
        m.projection[i] = regs.xf_reg_float(xf::kProjection + i);
        m.viewport[i] = regs.xf_reg_float(xf::kViewport + i);
    }
    m.key = hash_bytes(reinterpret_cast<const uint8_t*>(m.viewport), sizeof m.viewport, key);
    if (!call.vertices.empty()) {
        for (int i = 0; i < 3; ++i) m.bounds[i] = m.bounds[i + 3] = call.vertices[0].position[i];
        for (const VertexInput& v : call.vertices) {
            for (int i = 0; i < 3; ++i) {
                m.bounds[i] = std::min(m.bounds[i], v.position[i]);
                m.bounds[i + 3] = std::max(m.bounds[i + 3], v.position[i]);
            }
        }
    }
    return m;
}

bool VkRenderer::push_uniforms(const DrawUniforms& uniforms, uint32_t* offset) {
    Frame& f = frames_[frame_index_];
    if (last_uniform_offset_ == VK_WHOLE_SIZE || std::memcmp(&uniforms, &last_uniforms_, sizeof uniforms) != 0) {
        const VkDeviceSize bytes = (sizeof(DrawUniforms) + uniform_alignment_ - 1) & ~(uniform_alignment_ - 1);
        if (f.uniform_used + bytes > f.uniforms.size) return false;
        last_uniform_offset_ = f.uniform_used;
        std::memcpy(f.uniforms.mapped + f.uniform_used, &uniforms, sizeof uniforms);
        f.uniform_used += bytes;
        last_uniforms_ = uniforms;
    }
    *offset = static_cast<uint32_t>(last_uniform_offset_);
    return true;
}

bool VkRenderer::push_motion(VkDeviceSize* offset) {
    Frame& f = frames_[frame_index_];
    const size_t blocks = plan_.corrections.size() / kMotionSlots;
    if (f.uniform_used + blocks * motion_bytes_ > f.uniforms.size) return false;
    *offset = f.uniform_used;
    for (size_t b = 0; b < blocks; ++b) {
        MotionBlock& block = *reinterpret_cast<MotionBlock*>(f.uniforms.mapped + f.uniform_used);
        block.enabled[0] = 1;
        block.enabled[1] = block.enabled[2] = block.enabled[3] = 0;
        std::memcpy(block.slots, plan_.corrections.data() + b * kMotionSlots, sizeof block.slots);
        f.uniform_used += motion_bytes_;
    }
    return true;
}

void VkRenderer::record_draw(VkPipeline pipeline, VkDescriptorSet textures, const uint32_t offsets[2],
                             VkBuffer buffer, VkDeviceSize offset, uint32_t vertex_count, const VkRect2D& scissor) {
    // Vertex buffers hold whole OutputVertex records, so offsets become first vertices.
    const uint32_t first_vertex = static_cast<uint32_t>(offset / sizeof(OutputVertex));
    PendingDraw& p = pending_;
    if (has_pending_ && p.pipeline == pipeline && p.textures == textures && p.offsets[0] == offsets[0] &&
        p.offsets[1] == offsets[1] && p.buffer == buffer && p.first_vertex + p.vertex_count == first_vertex &&
        std::memcmp(&p.scissor, &scissor, sizeof scissor) == 0) {
        p.vertex_count += vertex_count;
        return;
    }
    submit_draw();
    p = {pipeline, textures, {offsets[0], offsets[1]}, buffer, first_vertex, vertex_count, scissor};
    has_pending_ = true;
}

void VkRenderer::submit_draw() {
    if (!has_pending_) return;
    has_pending_ = false;
    ensure_render_pass();
    const PendingDraw& p = pending_;
    Frame& f = frames_[frame_index_];
    if (p.pipeline != bound_pipeline_) {
        vkCmdBindPipeline(f.draw, VK_PIPELINE_BIND_POINT_GRAPHICS, p.pipeline);
        bound_pipeline_ = p.pipeline;
    }
    if (!uniforms_bound_ || p.offsets[0] != bound_offsets_[0] || p.offsets[1] != bound_offsets_[1]) {
        vkCmdBindDescriptorSets(f.draw, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout_, 0, 1, &f.uniform_set, 2,
                                p.offsets);
        bound_offsets_[0] = p.offsets[0];
        bound_offsets_[1] = p.offsets[1];
        uniforms_bound_ = true;
    }
    if (p.textures != bound_textures_) {
        vkCmdBindDescriptorSets(f.draw, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout_, 1, 1, &p.textures, 0,
                                nullptr);
        bound_textures_ = p.textures;
    }
    if (p.buffer != bound_vertices_) {
        const VkDeviceSize zero = 0;
        vkCmdBindVertexBuffers(f.draw, 0, 1, &p.buffer, &zero);
        bound_vertices_ = p.buffer;
    }
    if (std::memcmp(&p.scissor, &bound_scissor_, sizeof p.scissor) != 0) {
        vkCmdSetScissor(f.draw, 0, 1, &p.scissor);
        bound_scissor_ = p.scissor;
    }
    vkCmdDraw(f.draw, p.vertex_count, 1, p.first_vertex, 0);
}

void VkRenderer::draw(const Registers& regs, const DrawCall& call) {
    if (!initialized_) return;
    sync_pixel_format(regs);
    transform_vertices(regs, call, transformed_);
    triangles_.clear();
    const bool area = assemble_triangles(regs, call.primitive, transformed_, triangles_);
    bool skip = false;
    const PipelineState state = pipeline_state(regs, !area, &skip);
    Rect scissor = scissor_rect(regs);
    const Rect viewport = viewport_rect(regs);
    scissor = {std::max(scissor.x0, viewport.x0), std::max(scissor.y0, viewport.y0),
               std::min(scissor.x1, viewport.x1), std::min(scissor.y1, viewport.y1)};
    const VkDeviceSize vertex_bytes = triangles_.size() * sizeof(OutputVertex);
    if (skip || triangles_.empty() || scissor.empty() || vertex_bytes > kVertexBytes) {
        ++stats_.skipped_draws;
        return;
    }
    const VkPipeline p = pipeline(state);
    if (p == VK_NULL_HANDLE) return;

    // Motion slots: the draw's distinct position matrices, in order of first use.
    std::array<uint8_t, 64> slot_of;
    slot_of.fill(0xFF);
    uint32_t slots = 0;
    for (const VertexInput& v : call.vertices) {
        uint8_t& slot = slot_of[v.position_matrix & 63];
        if (slot == 0xFF) slot = static_cast<uint8_t>(slots++);
    }
    for (OutputVertex& v : triangles_) v.matrix = std::min<uint32_t>(slot_of[v.matrix & 63], kMotionSlots - 1);
    if (slots > kMotionSlots) slots = 0;  // too many matrices to interpolate

    // A recorded frame keeps its vertices for replays; otherwise they go to the frame's buffer.
    VkBuffer vertex_buffer = VK_NULL_HANDLE;
    VkDeviceSize vertex_offset = 0;
    uint8_t* vertices = interpolation_ ? record_vertices(vertex_bytes, &vertex_buffer, &vertex_offset) : nullptr;
    const bool recorded = vertices != nullptr;
    const VkDeviceSize uniform_bytes = (sizeof(DrawUniforms) + uniform_alignment_ - 1) & ~(uniform_alignment_ - 1);
    {
        Frame& f = frames_[frame_index_];
        if ((!vertices && f.vertex_used + vertex_bytes > f.vertices.size) ||
            f.uniform_used + uniform_bytes > f.uniforms.size) {
            flush();
        }
    }
    if (!vertices) {
        Frame& f = frames_[frame_index_];
        vertices = f.vertices.mapped + f.vertex_used;
        vertex_buffer = f.vertices.buffer;
        vertex_offset = f.vertex_used;
        f.vertex_used += vertex_bytes;
    }
    std::memcpy(vertices, triangles_.data(), vertex_bytes);

    DrawUniforms uniforms;
    build_draw_uniforms(regs, uniforms);
    std::array<Binding, 8> bindings;
    bindings.fill({dummy_.view, default_sampler_, kConvertNone, 1, 1});
    uint32_t bound_maps = 0;
    auto bind = [&](uint32_t map) {
        if (bound_maps & (1u << map)) return;
        bound_maps |= 1u << map;
        bindings[map] = bind_texture(regs, static_cast<int>(map));
    };
    for (uint32_t s = 0; s < tev_stages(regs); ++s) {
        const TevOrder order = tev_order(regs, s);
        if (order.enabled) bind(order.texmap);
    }
    for (uint32_t i = 0; i < indirect_stages(regs); ++i) bind(indirect_order(regs, i).texmap);
    for (int m = 0; m < 8; ++m) {
        uniforms.texture[m][0] = bindings[m].convert;
        uniforms.texture[m][1] = static_cast<int32_t>(bindings[m].width);
        uniforms.texture[m][2] = static_cast<int32_t>(bindings[m].height);
    }

    const VkDescriptorSet textures = texture_set(bindings);
    if (textures == VK_NULL_HANDLE) {
        ++stats_.skipped_draws;
        return;
    }
    uint32_t offsets[2] = {0, 0};  // no motion: the disabled block
    push_uniforms(uniforms, &offsets[0]);  // room was made above
    const VkRect2D rect = scaled(scissor.x0, scissor.y0, static_cast<uint32_t>(scissor.x1 - scissor.x0),
                                 static_cast<uint32_t>(scissor.y1 - scissor.y0));
    const uint32_t count = static_cast<uint32_t>(triangles_.size());
    record_draw(p, textures, offsets, vertex_buffer, vertex_offset, count, rect);
    ++stats_.draws;
    stats_.triangles += triangles_.size() / 3;

    Recording& r = recordings_[recording_];
    if (recorded && r.valid) {
        if (r.uniforms.empty() || std::memcmp(&r.uniforms.back(), &uniforms, sizeof uniforms) != 0) {
            r.uniforms.push_back(uniforms);
        }
        r.commands.push_back({Recording::Kind::Draw, static_cast<uint32_t>(r.draws.size())});
        r.draws.push_back({p, bindings, static_cast<uint32_t>(r.uniforms.size() - 1), rect, vertex_buffer,
                           vertex_offset, count});
        r.motion.push_back(draw_motion(regs, call, state, bound_maps, slot_of, slots));
    }
}

void VkRenderer::run_copy(Image& target, uint32_t out_w, uint32_t out_h, const CopyParams& params, VkImageLayout from,
                          VkImageLayout to) {
    VkCommandBuffer cmd = frames_[frame_index_].draw;
    constexpr VkPipelineStageFlags kDepthStages =
        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    constexpr VkAccessFlags kColorAccess = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    constexpr VkAccessFlags kDepthAccess =
        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    // The EFB becomes readable, the target writable (after earlier draws sampled it).
    const Efb& efb = *target_;
    transition(cmd, efb.color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    transition(cmd, efb.depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
               VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
               VK_ACCESS_SHADER_READ_BIT, kDepthStages, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    transition(cmd, target.image, VK_IMAGE_ASPECT_COLOR_BIT, from, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0,
               kColorAccess, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);

    VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    const bool per_sample = target.samples != VK_SAMPLE_COUNT_1_BIT;
    begin.renderPass = per_sample ? copy_sample_pass_ : copy_pass_;
    begin.framebuffer = target.framebuffer;
    begin.renderArea = {{0, 0}, {out_w, out_h}};
    vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, per_sample ? copy_sample_pipeline_ : copy_pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, copy_layout_, 0, 1, &efb.copy_set, 0, nullptr);
    vkCmdPushConstants(cmd, copy_layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof params, &params);
    const VkViewport viewport{0, 0, static_cast<float>(out_w), static_cast<float>(out_h), 0.0f, 1.0f};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &begin.renderArea);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRenderPass(cmd);

    const bool sampled = to == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const bool attachment = to == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    transition(cmd, target.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, to,
               VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
               attachment ? kColorAccess : VkAccessFlags{sampled ? VK_ACCESS_SHADER_READ_BIT : VK_ACCESS_TRANSFER_READ_BIT},
               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
               attachment ? VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
               : sampled  ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                          : VK_PIPELINE_STAGE_TRANSFER_BIT);
    transition(cmd, efb.color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
               VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0, kColorAccess, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    transition(cmd, efb.depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
               VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, 0, kDepthAccess, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
               kDepthStages);
}

void VkRenderer::sync_pixel_format(const Registers& regs) {
    const uint32_t format = bits(regs.bp[bp::kPeControl], 0, 3);
    if (format > 2 || format == target_->format) return;  // Z24 copies and YUV formats leave colors alone
    Recording& r = recordings_[recording_];
    if (interpolation_ && r.valid) {
        r.commands.push_back({Recording::Kind::Format, static_cast<uint32_t>(r.formats.size())});
        r.formats.push_back(format);
    }
    apply_pixel_format(format);
}

void VkRenderer::apply_pixel_format(uint32_t format) {
    if (format > 2 || format == target_->format) return;
    const bool reinterpret = target_->format <= 1 && format <= 1;
    const uint32_t previous = target_->format;
    target_->format = format;
    if (!reinterpret) return;

    end_render_pass();
    CopyParams params{};
    params.rect[2] = static_cast<int32_t>(efb_width()), params.rect[3] = static_cast<int32_t>(efb_height());
    params.mode[0] = previous == 0 ? 3 : 4;
    params.scale[0] = static_cast<int32_t>(scale_);
    rewrite_efb(params);
    if (!replaying_) ++stats_.format_changes;
}

void VkRenderer::rewrite_efb(const CopyParams& params) {
    Efb& efb = *target_;
    run_copy(efb.spare, efb_width(), efb_height(), params, VK_IMAGE_LAYOUT_UNDEFINED,
             VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    std::swap(efb.color, efb.spare);
    std::swap(efb.framebuffer, efb.spare_framebuffer);
    std::swap(efb.copy_set, efb.spare_copy_set);
}

VkRenderer::CopyCommand VkRenderer::decode_copy(const Registers& regs, uint32_t execute) const {
    CopyCommand c;
    const uint32_t source = regs.bp[bp::kCopySource], size = regs.bp[bp::kCopySize];
    c.x = static_cast<int32_t>(std::min(bits(source, 0, 10), kEfbWidth - 1));
    c.y = static_cast<int32_t>(std::min(bits(source, 10, 10), kEfbHeight - 1));
    c.w = std::min(bits(size, 0, 10) + 1, kEfbWidth - static_cast<uint32_t>(c.x));
    c.h = std::min(bits(size, 10, 10) + 1, kEfbHeight - static_cast<uint32_t>(c.y));
    c.dest = (regs.bp[bp::kCopyDest] & 0xFFFFFF) << 5;
    c.display = bits(execute, 14, 1);
    c.no_alpha = bits(regs.bp[bp::kPeControl], 0, 3) != 1;
    c.depth = bits(regs.bp[bp::kPeControl], 0, 3) == 3;  // Z24: the copy reads the depth buffer

    CopyParams& params = c.params;
    params.rect[0] = c.x, params.rect[1] = c.y;
    params.rect[2] = static_cast<int32_t>(c.w), params.rect[3] = static_cast<int32_t>(c.h);
    params.mode[0] = c.depth ? 1 : c.no_alpha ? 2 : 0;
    params.mode[3] = static_cast<int32_t>(bits(execute, 0, 2));
    // The seven vertical filter taps; an unprogrammed (all zero) filter passes lines through.
    const uint32_t f0 = regs.bp[bp::kCopyFilter0], f1 = regs.bp[bp::kCopyFilter1];
    int32_t taps[7];
    int32_t sum = 0;
    for (int i = 0; i < 7; ++i) {
        taps[i] = static_cast<int32_t>(bits(i < 4 ? f0 : f1, 6 * (i % 4), 6));
        sum += taps[i];
    }
    if (sum == 0) taps[3] = 64;
    std::copy(taps, taps + 4, params.filter0);
    std::copy(taps + 4, taps + 7, params.filter1);

    if (c.display) {
        // The external frame buffer has `h * 256 / yscale` lines.
        const uint32_t yscale = bits(regs.bp[bp::kCopyYScale], 0, 9);
        c.lines = std::clamp(yscale != 0 ? c.h * 256 / yscale : c.h, 1u, kDisplayMaxHeight);
        params.mode[2] = static_cast<int32_t>(bits(execute, 7, 2));  // gamma
        params.filter1[3] = static_cast<int32_t>(c.lines);
    } else {
        // Copy format: bits 4-6 are its low three bits, bit 3 the high one.
        const uint32_t format = bits(execute, 4, 3) | bits(execute, 3, 1) << 3;
        const bool half = bits(execute, 9, 1);
        c.out_w = half ? std::max(c.w / 2, 1u) : c.w;
        c.out_h = half ? std::max(c.h / 2, 1u) : c.h;
        params.mode[1] = half;
        params.filter1[3] = static_cast<int32_t>(c.h);
        c.convert = c.depth ? depth_convert_mode(format) : copy_convert_mode(format, bits(execute, 15, 1));
        c.format = format;
        c.stride = bits(regs.bp[bp::kCopyStride], 0, 10) * 32;
    }

    if (bits(execute, 11, 1)) {
        // The clear writes only what the color, alpha and Z update masks allow.
        const uint32_t blend = regs.bp[bp::kBlendMode];
        const uint32_t ar = regs.bp[bp::kClearAR], gb = regs.bp[bp::kClearGB];
        c.clear_color = bits(blend, 3, 1);
        // Without alpha in the EFB the alpha follows the color: a depth-only clear stays depth-only.
        c.clear_alpha = c.no_alpha ? c.clear_color : bits(blend, 4, 1);
        c.clear_depth = bits(regs.bp[bp::kZMode], 4, 1);
        c.clear_rgba[0] = static_cast<uint8_t>(bits(ar, 0, 8));
        c.clear_rgba[1] = static_cast<uint8_t>(bits(gb, 8, 8));
        c.clear_rgba[2] = static_cast<uint8_t>(bits(gb, 0, 8));
        c.clear_rgba[3] = static_cast<uint8_t>(bits(ar, 8, 8));
        c.clear_z = static_cast<float>(bits(regs.bp[bp::kClearZ], 0, 24)) / 16777216.0f;
    }
    return c;
}

void VkRenderer::copy(const Registers& regs, uint32_t execute) {
    if (!initialized_) return;
    Recording& r = recordings_[recording_];
    sync_pixel_format(regs);
    CopyCommand command = decode_copy(regs, execute);
    if (interpolation_ && r.valid) {
        if (!command.display) r.latest_copy[command.dest] = static_cast<uint32_t>(r.copies.size());
        r.commands.push_back({Recording::Kind::Copy, static_cast<uint32_t>(r.copies.size())});
        r.copies.push_back(command);
    }
    execute_copy(command, false);
    if (command.display && interpolation_) finish_recording(command);
}

void VkRenderer::execute_copy(const CopyCommand& c, bool replay) {
    const int32_t s = static_cast<int32_t>(scale_);
    CopyParams params = c.params;
    for (int32_t& v : params.rect) v *= s;
    params.filter1[3] *= s;
    params.scale[0] = s;
    if (c.display && scale_ > 1 && !options_.copy_filter) {
        // Above 1x the deflicker blur for interlaced TVs only softens the picture: its
        // taps all go to the line itself, so the brightness (their sum) stays the same.
        const int32_t sum = params.filter0[0] + params.filter0[1] + params.filter0[2] + params.filter0[3] +
                            params.filter1[0] + params.filter1[1] + params.filter1[2];
        params.filter0[0] = params.filter0[1] = params.filter0[2] = 0;
        params.filter0[3] = sum;
        params.filter1[0] = params.filter1[1] = params.filter1[2] = 0;
    }

    end_render_pass();
    bool readback = false;
    if (c.display) {
        run_copy(display_, c.w * scale_, c.lines * scale_, params, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                 VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        display_width_ = c.w * scale_;
        display_height_ = c.lines * scale_;
        if (!replay) ++stats_.display_copies;
    } else if (replay) {
        // Replays redo the copies the recorded frame made and then sampled, into copy
        // targets of their own. A copy only later frames sample (a frame's feedback, a
        // portrait rendered once) keeps the frame as the game drew it, not an in-between pose.
        EfbCopy* target = c.refresh_on_replay ? replay_copy(c) : nullptr;
        if (target) {
            run_copy(target->image, c.out_w * scale_, c.out_h * scale_, params,
                     target->sampled_layout ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            target->sampled_layout = true;
        }
    } else {
        const uint32_t out_w = c.out_w * scale_, out_h = c.out_h * scale_;
        EfbCopy& target = efb_copies_[c.dest];
        bool ready = true;
        // A replay of the current or newest recording samples the image as it is.
        const bool pinned =
            interpolation_ && target.pinned_serial != 0 && target.pinned_serial + 1 >= recording_serial_;
        if (pinned || target.image.width != out_w || target.image.height != out_h) {
            if (target.image.image) retire(target.image);
            target = {};
            if (!create_image(out_w, out_h, 1, kColorFormat,
                              VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT,
                              target.image, nullptr) ||
                !create_framebuffer(target.image, nullptr)) {
                destroy(target.image);
                efb_copies_.erase(c.dest);
                ready = false;
            }
        }
        if (ready) {
            run_copy(target.image, out_w, out_h, params,
                     target.sampled_layout ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            target.sampled_layout = true;
            target.used_frame = frame_counter_;
            target.convert = c.convert;
            // The copy's texels go to guest memory after its clear has been recorded too.
            readback = options_.copy_readback && record_readback(c, params);
            target.written_back = false;
            if (!readback) {
                // Mark the destination so a later texture load of this address finds the
                // copy, unless the guest has written something else there in the meantime.
                target.marker = 0x52534843u ^ (next_marker_++ * 0x9E3779B1u);
                if (Memory::is_mapped(c.dest, 8)) {
                    mem_.write32(c.dest, target.marker);
                    mem_.write32(c.dest + 4, ~target.marker);
                }
            }
            ++stats_.efb_copies;
        } else {
            return;  // as before: no target, no clear
        }
    }

    const VkRect2D rect = scaled(c.x, c.y, c.w, c.h);
    if (c.clear_color != c.clear_alpha) {
        ensure_render_pass();
        VkCommandBuffer cmd = frames_[frame_index_].draw;
        CopyParams fill{};
        for (int i = 0; i < 4; ++i) fill.filter0[i] = c.clear_rgba[i];
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, fill_pipelines_[c.clear_color ? 0 : 1]);
        vkCmdPushConstants(cmd, copy_layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof fill, &fill);
        vkCmdSetScissor(cmd, 0, 1, &rect);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        bound_pipeline_ = VK_NULL_HANDLE;
        bound_scissor_ = {{-1, -1}, {0, 0}};
    }
    VkClearAttachment attachments[2];
    uint32_t count = 0;
    if (c.clear_color && c.clear_alpha) {
        attachments[count].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        attachments[count].colorAttachment = 0;
        attachments[count].clearValue.color = {{c.clear_rgba[0] / 255.0f, c.clear_rgba[1] / 255.0f,
                                                c.clear_rgba[2] / 255.0f, c.no_alpha ? 1.0f : c.clear_rgba[3] / 255.0f}};
        ++count;
    }
    if (c.clear_depth) {
        attachments[count].aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        attachments[count].clearValue.depthStencil = {c.clear_z, 0};
        ++count;
    }
    if (count > 0) {
        ensure_render_pass();
        const VkClearRect clear{rect, 0, 1};
        vkCmdClearAttachments(frames_[frame_index_].draw, count, attachments, 1, &clear);
    }
    if (readback) write_back(c, efb_copies_[c.dest]);
    if (c.display) flush();
}

VkRenderer::EfbCopy* VkRenderer::replay_copy(const CopyCommand& c) {
    const uint32_t width = c.out_w * scale_, height = c.out_h * scale_;
    const uint64_t key = uint64_t{c.dest} | uint64_t{c.out_w} << 32 | uint64_t{c.out_h} << 48;
    EfbCopy& copy = replay_copies_[key];
    copy.used_frame = frame_counter_;
    if (copy.image.image) return &copy;
    if (!create_image(width, height, 1, kColorFormat, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                      VK_IMAGE_ASPECT_COLOR_BIT, copy.image, nullptr) ||
        !create_framebuffer(copy.image, nullptr)) {
        destroy(copy.image);
        replay_copies_.erase(key);
        return nullptr;
    }
    copy.convert = c.convert;
    return &copy;
}

int32_t VkRenderer::mark_copy_sampled(uint32_t address) {
    Recording& r = recordings_[recording_];
    const auto it = r.latest_copy.find(address);
    if (it == r.latest_copy.end()) return -1;
    r.copies[it->second].refresh_on_replay = true;
    return static_cast<int32_t>(it->second);
}

void VkRenderer::finish_recording(const CopyCommand& display) {
    // A frame that needs the EFB beyond its starting clear has the next ones keep theirs for
    // a while: games do that every frame or not at all, and a frame without it is not
    // interpolated.
    constexpr uint32_t kPreserveFrames = 120;
    Recording& done = recordings_[recording_];
    if (done.valid) {
        ++stats_.recorded_frames;
        done.needs_start = reads_beyond_start(done);
    }
    if (done.valid && done.needs_start) {
        preserve_frames_ = kPreserveFrames;
    } else if (preserve_frames_ > 0) {
        --preserve_frames_;
    }
    recording_ = (recording_ + 1) % kRecordingSlots;
    ++recording_serial_;
    // The oldest slot: its frame is neither replayed nor paired any more.
    Recording& next = recordings_[recording_];
    wait_for_submission(next.read_serial);
    for (const Image& image : next.keepalive) frames_[frame_index_].retired_images.push_back(image);
    next.keepalive.clear();
    next.commands.clear();
    next.draws.clear();
    next.motion.clear();
    next.uniforms.clear();
    next.copies.clear();
    next.latest_copy.clear();
    next.formats.clear();
    next.chunk = 0;
    next.chunk_used = 0;
    next.initial_format = efb_.format;
    next.start = display;
    next.needs_start = false;
    next.start_snapshot = -1;
    next.start_rect_count = 0;
    next.valid = true;
    if (preserve_frames_ > 0) preserve_start(next);

    replay_ready_ = false;
    shown_alpha_ = 1.0f;  // the display copy just made shows the newest frame
}

bool VkRenderer::reads_beyond_start(const Recording& r) const {
    const CopyCommand& start = r.start;
    if (!start.clear_color || !start.clear_alpha || !start.clear_depth) return true;
    for (const CopyCommand& c : r.copies) {
        if (!c.display && !c.refresh_on_replay) continue;
        // The EFB lines and columns the copy shader loads (see load() in shaders.cpp).
        int32_t x0 = c.x, x1 = c.x + static_cast<int32_t>(c.w);
        int32_t y0 = c.y, y1 = c.y + static_cast<int32_t>(c.h);
        if (c.params.mode[1] != 0) {
            // Half size: the 2x2 boxes of the output, from the top left.
            x1 = std::min<int32_t>(kEfbWidth, c.x + static_cast<int32_t>(c.out_w * 2));
            y1 = c.y + static_cast<int32_t>(c.out_h * 2);
            if ((c.params.mode[3] & 2) != 0) y1 = std::min(y1, c.y + static_cast<int32_t>(c.h));
            y1 = std::min<int32_t>(kEfbHeight, y1);
        } else if (!c.depth && !(c.display && scale_ > 1 && !options_.copy_filter)) {
            // Vertical filter taps one line above and below, unless clamped to the source.
            if (c.params.filter0[0] + c.params.filter0[1] != 0 && (c.params.mode[3] & 1) == 0) {
                y0 = std::max(0, y0 - 1);
            }
            if (c.params.filter1[1] + c.params.filter1[2] != 0 && (c.params.mode[3] & 2) == 0) {
                y1 = std::min<int32_t>(kEfbHeight, y1 + 1);
            }
        }
        if (start.x > x0 || start.y > y0 || start.x + static_cast<int32_t>(start.w) < x1 ||
            start.y + static_cast<int32_t>(start.h) < y1) {
            return true;
        }
    }
    return false;
}

uint32_t VkRenderer::start_rects(const CopyCommand& start, std::array<VkRect2D, 4>& rects) const {
    const uint32_t width = efb_width(), height = efb_height();
    if (!start.clear_color || !start.clear_alpha || !start.clear_depth) {
        rects[0] = {{0, 0}, {width, height}};
        return 1;
    }
    // The bands above and below the cleared rectangle, then those beside it.
    const VkRect2D cleared = scaled(start.x, start.y, start.w, start.h);
    const uint32_t x0 = static_cast<uint32_t>(cleared.offset.x), y0 = static_cast<uint32_t>(cleared.offset.y);
    const uint32_t x1 = x0 + cleared.extent.width, y1 = y0 + cleared.extent.height;
    uint32_t count = 0;
    if (y0 > 0) rects[count++] = {{0, 0}, {width, y0}};
    if (y1 < height) rects[count++] = {{0, static_cast<int32_t>(y1)}, {width, height - y1}};
    if (x0 > 0) rects[count++] = {{0, static_cast<int32_t>(y0)}, {x0, y1 - y0}};
    if (x1 < width) rects[count++] = {{static_cast<int32_t>(x1), static_cast<int32_t>(y0)}, {width - x1, y1 - y0}};
    return count;
}

namespace {

// Copies `rects` of a color and a depth image into another pair of the same size and samples.
void copy_rects(VkCommandBuffer cmd, VkImage src_color, VkImage src_depth, VkImage dst_color, VkImage dst_depth,
                const std::array<VkRect2D, 4>& rects, uint32_t count) {
    for (const VkImageAspectFlags aspect : {VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_ASPECT_DEPTH_BIT}) {
        std::array<VkImageCopy, 4> regions{};
        for (uint32_t i = 0; i < count; ++i) {
            regions[i].srcSubresource = regions[i].dstSubresource = {aspect, 0, 0, 1};
            regions[i].srcOffset = regions[i].dstOffset = {rects[i].offset.x, rects[i].offset.y, 0};
            regions[i].extent = {rects[i].extent.width, rects[i].extent.height, 1};
        }
        const bool color = aspect == VK_IMAGE_ASPECT_COLOR_BIT;
        vkCmdCopyImage(cmd, color ? src_color : src_depth, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       color ? dst_color : dst_depth, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, count, regions.data());
    }
}

constexpr VkPipelineStageFlags kDepthTestStages =
    VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
constexpr VkAccessFlags kColorAttachmentAccess =
    VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
constexpr VkAccessFlags kDepthAttachmentAccess =
    VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;

}  // namespace

void VkRenderer::preserve_start(Recording& r) {
    r.start_rect_count = start_rects(r.start, r.start_rects);
    if (r.start_rect_count == 0) return;  // the clear covered everything
    const size_t slot = recording_serial_ % starts_.size();
    StartSnapshot& snapshot = starts_[slot];
    if (snapshot.color.image == VK_NULL_HANDLE) {
        const VkImageUsageFlags transfer = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if (!create_image(efb_width(), efb_height(), 1, kColorFormat, transfer, VK_IMAGE_ASPECT_COLOR_BIT,
                          snapshot.color, nullptr, samples_) ||
            !create_image(efb_width(), efb_height(), 1, kDepthFormat, transfer, VK_IMAGE_ASPECT_DEPTH_BIT,
                          snapshot.depth, nullptr, samples_)) {
            destroy(snapshot.color);
            destroy(snapshot.depth);
            return;  // the frame is not interpolated if it turns out to need it
        }
    }
    // Called right after the display copy's flush: nothing of the new frame is recorded yet.
    end_render_pass();
    VkCommandBuffer cmd = frames_[frame_index_].draw;
    const Efb& efb = efb_;
    transition(cmd, efb.color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    transition(cmd, efb.depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
               VK_ACCESS_TRANSFER_READ_BIT, kDepthTestStages, VK_PIPELINE_STAGE_TRANSFER_BIT);
    // Replays of the frame two recordings back may still be reading the snapshot.
    transition(cmd, snapshot.color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
               VK_PIPELINE_STAGE_TRANSFER_BIT);
    transition(cmd, snapshot.depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
               VK_PIPELINE_STAGE_TRANSFER_BIT);
    copy_rects(cmd, efb.color.image, efb.depth.image, snapshot.color.image, snapshot.depth.image, r.start_rects,
               r.start_rect_count);
    for (const auto& [image, aspect] : {std::pair{snapshot.color.image, VK_IMAGE_ASPECT_COLOR_BIT},
                                        std::pair{snapshot.depth.image, VK_IMAGE_ASPECT_DEPTH_BIT}}) {
        transition(cmd, image, aspect, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                   VK_PIPELINE_STAGE_TRANSFER_BIT);
    }
    transition(cmd, efb.color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
               VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0, kColorAttachmentAccess, VK_PIPELINE_STAGE_TRANSFER_BIT,
               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    transition(cmd, efb.depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
               VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, 0, kDepthAttachmentAccess,
               VK_PIPELINE_STAGE_TRANSFER_BIT, kDepthTestStages);
    r.start_snapshot = static_cast<int32_t>(slot);
    ++stats_.preserved_starts;
}

void VkRenderer::restore_start(const Recording& r) {
    const StartSnapshot& snapshot = starts_[static_cast<size_t>(r.start_snapshot)];
    end_render_pass();
    VkCommandBuffer cmd = frames_[frame_index_].draw;
    const Efb& efb = *target_;
    // Earlier draws and copies of the replay EFB (the last replay) come first.
    transition(cmd, efb.color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    transition(cmd, efb.depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
               VK_ACCESS_TRANSFER_WRITE_BIT, kDepthTestStages, VK_PIPELINE_STAGE_TRANSFER_BIT);
    copy_rects(cmd, snapshot.color.image, snapshot.depth.image, efb.color.image, efb.depth.image, r.start_rects,
               r.start_rect_count);
    transition(cmd, efb.color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
               VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, kColorAttachmentAccess,
               VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    transition(cmd, efb.depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
               VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, kDepthAttachmentAccess,
               VK_PIPELINE_STAGE_TRANSFER_BIT, kDepthTestStages);
}

bool VkRenderer::record_readback(const CopyCommand& c, const CopyParams& params) {
    if (copy_texture_format(c.format) == UINT32_MAX) return false;
    if (readback_image_.image == VK_NULL_HANDLE) {
        const VkDeviceSize bytes = VkDeviceSize{kEfbWidth} * kEfbHeight * 4;
        if (!create_image(kEfbWidth, kEfbHeight, 1, kColorFormat,
                          VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                          VK_IMAGE_ASPECT_COLOR_BIT, readback_image_, nullptr) ||
            !create_framebuffer(readback_image_, nullptr) ||
            !create_buffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, readback_buffer_, nullptr)) {
            destroy(readback_image_);
            destroy(readback_buffer_);
            return false;
        }
    }
    // One output pixel per GX pixel, read at the center of its square in a scaled EFB.
    CopyParams native = params;
    native.scale[1] = static_cast<int32_t>(scale_);
    native.scale[2] = static_cast<int32_t>(scale_ / 2);
    run_copy(readback_image_, c.out_w, c.out_h, native, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkCommandBuffer cmd = frames_[frame_index_].draw;
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {c.out_w, c.out_h, 1};
    vkCmdCopyImageToBuffer(cmd, readback_image_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback_buffer_.buffer, 1,
                           &region);
    VkBufferMemoryBarrier host_read{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    host_read.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    host_read.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    host_read.srcQueueFamilyIndex = host_read.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    host_read.buffer = readback_buffer_.buffer;
    host_read.size = VK_WHOLE_SIZE;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &host_read,
                         0, nullptr);
    return true;
}

void VkRenderer::write_back(const CopyCommand& c, EfbCopy& target) {
    // The guest may read the texture as soon as it has synchronized with the GPU, which
    // its GXCopyTex call stands in for here.
    flush();
    wait_for_submission(submissions_);

    const size_t texels = size_t{c.out_w} * c.out_h;
    readback_texels_.assign(readback_buffer_.mapped, readback_buffer_.mapped + texels * 4);
    for (size_t i = 0; i < texels; ++i) convert_copy_texel(c.convert, &readback_texels_[i * 4]);
    const uint32_t format = copy_texture_format(c.format);
    readback_tiles_.resize(texture_byte_size(format, c.out_w, c.out_h));
    encode_texture(format, c.out_w, c.out_h, readback_texels_.data(), readback_tiles_.data());

    const TextureTile tile = texture_tile(format);
    target.written_back = true;
    target.rows = (c.out_h + tile.height - 1) / tile.height;
    target.row_bytes = (c.out_w + tile.width - 1) / tile.width * tile.bytes;
    // An unprogrammed stride packs the rows.
    target.stride = c.stride != 0 ? c.stride : target.row_bytes;
    for (uint32_t row = 0; row < target.rows; ++row) {
        // Rows past the end of RAM are dropped.
        mem_.copy_in(c.dest + row * target.stride,
                     {readback_tiles_.data() + size_t{row} * target.row_bytes, target.row_bytes});
    }
    target.hash = written_hash(target, c.dest);
    target.checked_frame = frame_counter_;
    ++stats_.copy_readbacks;
}

uint64_t VkRenderer::written_hash(const EfbCopy& copy, uint32_t address) const {
    uint64_t hash = 0;
    for (uint32_t row = 0; row < copy.rows; ++row) {
        const uint32_t at = address + row * copy.stride;
        if (Memory::is_mapped(at, copy.row_bytes)) hash = hash_bytes(mem_.host(at), copy.row_bytes, hash ^ row);
    }
    return hash;
}

bool VkRenderer::copy_intact(EfbCopy& copy, uint32_t address) {
    if (!copy.written_back) {
        return Memory::is_mapped(address, 8) && mem_.read32(address) == copy.marker &&
               mem_.read32(address + 4) == ~copy.marker;
    }
    // Like other textures, checked again once per frame and after GXInvalidateTexAll.
    if (copy.checked_frame != frame_counter_) {
        if (written_hash(copy, address) != copy.hash) return false;
        copy.checked_frame = frame_counter_;
    }
    return true;
}

void VkRenderer::set_interpolation(bool enabled) {
    if (enabled == interpolation_) return;
    for (Recording& r : recordings_) {
        for (const Image& image : r.keepalive) frames_[frame_index_].retired_images.push_back(image);
        r.keepalive.clear();
        r.valid = false;
    }
    for (auto& [key, copy] : replay_copies_) frames_[frame_index_].retired_images.push_back(copy.image);
    replay_copies_.clear();
    for (auto& [address, copy] : efb_copies_) copy.pinned_serial = 0;
    preserve_frames_ = 0;
    replay_ready_ = false;
    interpolation_ = enabled;
}

void VkRenderer::prepare_replay() {
    const Recording& newest = recordings_[(recording_ + kRecordingSlots - 1) % kRecordingSlots];
    const Recording& previous = recordings_[(recording_ + kRecordingSlots - 2) % kRecordingSlots];
    if (previous.valid) {
        matches_ = match_draws(previous.motion, newest.motion);
    } else {
        matches_.clear();  // nothing moves
    }
    prepare_motion(previous.motion, newest.motion, matches_, plan_);

    replay_steps_.clear();
    replay_bindings_.clear();
    auto same_textures = [](const DrawRecord& a, const DrawRecord& b) {
        for (size_t i = 0; i < a.bindings.size(); ++i) {
            if (a.bindings[i].view != b.bindings[i].view || a.bindings[i].sampler != b.bindings[i].sampler) return false;
        }
        return true;
    };
    std::unordered_map<uint64_t, uint32_t> binding_ids;
    for (const Recording::Command& command : newest.commands) {
        if (command.kind != Recording::Kind::Draw) {
            replay_steps_.push_back({command.kind, command.index, 0, 0, -1});
            continue;
        }
        const DrawRecord& d = newest.draws[command.index];
        const int32_t first = plan_.first[command.index];
        const int32_t motion = first < 0 ? -1 : first / static_cast<int32_t>(kMotionSlots);
        // Games often draw a triangle or two per GXBegin: consecutive draws alike go out as one.
        if (!replay_steps_.empty() && replay_steps_.back().kind == Recording::Kind::Draw) {
            ReplayStep& run = replay_steps_.back();
            const DrawRecord& r = newest.draws[run.index];
            if (motion == run.motion && d.pipeline == r.pipeline && d.uniforms == r.uniforms &&
                d.vertex_buffer == r.vertex_buffer &&
                d.vertex_offset == r.vertex_offset + VkDeviceSize{run.vertex_count} * sizeof(OutputVertex) &&
                std::memcmp(&d.scissor, &r.scissor, sizeof d.scissor) == 0 && same_textures(d, r)) {
                run.vertex_count += d.vertex_count;
                continue;
            }
        }
        // Texture copies the replay redoes are sampled from its own copy targets.
        std::array<Binding, 8> bindings = d.bindings;
        for (Binding& b : bindings) {
            if (b.copy < 0 || !newest.copies[b.copy].refresh_on_replay) continue;
            if (const EfbCopy* copy = replay_copy(newest.copies[b.copy])) b.view = copy->image.view;
        }
        uint64_t key = 0;
        for (const Binding& b : bindings) {
            key = (key ^ reinterpret_cast<uint64_t>(b.view)) * 0x100000001B3ull;
            key = (key ^ reinterpret_cast<uint64_t>(b.sampler)) * 0x100000001B3ull;
        }
        auto same = [&](const std::array<Binding, 8>& other) {
            for (size_t i = 0; i < bindings.size(); ++i) {
                if (bindings[i].view != other[i].view || bindings[i].sampler != other[i].sampler) return false;
            }
            return true;
        };
        auto [it, added] = binding_ids.try_emplace(key, static_cast<uint32_t>(replay_bindings_.size()));
        if (added) {
            replay_bindings_.push_back(bindings);
        } else if (!same(replay_bindings_[it->second])) {
            it->second = static_cast<uint32_t>(replay_bindings_.size());  // a hash collision: keep both
            replay_bindings_.push_back(bindings);
        }
        replay_steps_.push_back({Recording::Kind::Draw, command.index, d.vertex_count, it->second, motion});
    }
    replay_ready_ = true;
}

VkRenderer::Interpolated VkRenderer::render_interpolated(float alpha) {
    if (!initialized_ || !interpolation_) return Interpolated::None;
    const Recording& newest = recordings_[(recording_ + kRecordingSlots - 1) % kRecordingSlots];
    // A replay starts from the EFB the newest frame started with: the clear of the display
    // copy before it, and beyond that what was kept of the guest's EFB, if it needs that.
    if (!newest.valid || newest.commands.empty()) return Interpolated::None;
    if (newest.needs_start && newest.start_snapshot < 0) return Interpolated::None;
    alpha = std::clamp(alpha, 0.0f, 1.0f);
    if (alpha >= 1.0f && shown_alpha_ >= 1.0f) return Interpolated::Unchanged;
    if (!replay_ready_) prepare_replay();
    // Motion blocks beyond what a uniform buffer holds are not moved (never seen in practice).
    bool moving = alpha < 1.0f && plan_.interpolated > 0 &&
                  plan_.motions.size() / kMotionSlots * motion_bytes_ <= kUniformBytes / 2;
    if (!moving && shown_alpha_ >= 1.0f) return Interpolated::Unchanged;
    if (moving) evaluate_motion(plan_, alpha);

    // The replay EFB starts as the guest's started the frame. Draws of the next frame
    // recorded so far go out first.
    end_render_pass();
    replaying_ = true;
    target_ = &replay_efb_;
    replay_efb_.format = newest.initial_format;
    if (newest.needs_start) restore_start(newest);
    // Without a kept start the clear covers everything the replay reads, so it can cover
    // the whole EFB.
    const CopyCommand& start = newest.start;
    if (start.clear_color && start.clear_alpha && start.clear_depth) {
        VkClearAttachment clears[2] = {};
        clears[0].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        clears[0].clearValue.color = {{start.clear_rgba[0] / 255.0f, start.clear_rgba[1] / 255.0f,
                                       start.clear_rgba[2] / 255.0f, start.no_alpha ? 1.0f : start.clear_rgba[3] / 255.0f}};
        clears[1].aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        clears[1].clearValue.depthStencil = {start.clear_z, 0};
        ensure_render_pass();
        const VkClearRect rect{newest.needs_start ? scaled(start.x, start.y, start.w, start.h)
                                                  : VkRect2D{{0, 0}, {efb_width(), efb_height()}},
                               0, 1};
        vkCmdClearAttachments(frames_[frame_index_].draw, 2, clears, 1, &rect);
    }
    // Uniforms, texture sets and motion blocks go into the frame's own buffers once per
    // replay, and again into the next frame's when a full uniform buffer flushes midway.
    VkDeviceSize motion_offset = 0;
    auto start_frame = [&] {
        replay_uniforms_.assign(newest.uniforms.size(), UINT32_MAX);
        replay_sets_.assign(replay_bindings_.size(), VK_NULL_HANDLE);
        last_uniform_offset_ = VK_WHOLE_SIZE;
        if (moving && !push_motion(&motion_offset)) {
            flush();
            push_motion(&motion_offset);  // an empty buffer holds them (checked above)
        }
    };
    start_frame();
    for (const ReplayStep& step : replay_steps_) {
        if (step.kind == Recording::Kind::Copy) {
            execute_copy(newest.copies[step.index], true);
            continue;
        }
        if (step.kind == Recording::Kind::Format) {
            apply_pixel_format(newest.formats[step.index]);
            continue;
        }
        const DrawRecord& d = newest.draws[step.index];
        if (replay_uniforms_[d.uniforms] == UINT32_MAX &&
            !push_uniforms(newest.uniforms[d.uniforms], &replay_uniforms_[d.uniforms])) {
            flush();
            start_frame();
            push_uniforms(newest.uniforms[d.uniforms], &replay_uniforms_[d.uniforms]);
        }
        VkDescriptorSet& textures = replay_sets_[step.bindings];
        if (textures == VK_NULL_HANDLE) textures = texture_set(replay_bindings_[step.bindings]);
        if (textures == VK_NULL_HANDLE) continue;
        const uint32_t offsets[2] = {
            replay_uniforms_[d.uniforms],
            moving && step.motion >= 0 ? static_cast<uint32_t>(motion_offset + step.motion * motion_bytes_) : 0u};
        record_draw(d.pipeline, textures, offsets, d.vertex_buffer, d.vertex_offset, step.vertex_count, d.scissor);
    }
    // The display copy that ends every recording has submitted the replay.
    replaying_ = false;
    target_ = &efb_;
    shown_alpha_ = moving ? alpha : 1.0f;
    ++stats_.interpolated_frames;
    if (moving) stats_.interpolated_draws += plan_.interpolated;
    return Interpolated::Rendered;
}

bool VkRenderer::replay_finished() const {
    auto done = [this](const Frame& f) { return !f.pending || vkGetFenceStatus(device_, f.fence) == VK_SUCCESS; };
    // A slot submitted again since was waited for before it was reused.
    const Frame& replay = frames_[replay_slot_];
    if (replay.serial == replay_serial_ && !done(replay)) return false;
    // The next replay's closing flush() begins this slot, waiting for its fence.
    if (!done(frames_[(frame_index_ + 1) % frames_.size()])) return false;
    // A replay that fills the frame's uniform buffer flushes midway into a slot not checked
    // above, so it must fit in what is left (an upper bound before prepare_replay()).
    const Recording& newest = recordings_[(recording_ + kRecordingSlots - 1) % kRecordingSlots];
    if (!newest.valid) return true;
    const VkDeviceSize draw_bytes = (sizeof(DrawUniforms) + uniform_alignment_ - 1) & ~(uniform_alignment_ - 1);
    VkDeviceSize motion_needed = std::min<VkDeviceSize>(newest.draws.size() * motion_bytes_, kUniformBytes / 2);
    if (replay_ready_) {
        motion_needed = plan_.motions.size() / kMotionSlots * motion_bytes_;
        if (motion_needed > kUniformBytes / 2) motion_needed = 0;  // not moved (see render_interpolated())
    }
    const Frame& f = frames_[frame_index_];
    return f.uniform_used + motion_needed + newest.uniforms.size() * draw_bytes <= f.uniforms.size;
}

void VkRenderer::invalidate_textures() {
    // Content hashes are re-checked on the next use of every texture.
    for (auto& [key, texture] : textures_) texture.checked_frame = 0;
    for (auto& [address, copy] : efb_copies_) copy.checked_frame = 0;
}

bool VkRenderer::read_image(VkImage image, VkImageLayout layout, uint32_t width, uint32_t height,
                            std::vector<uint8_t>& rgba, std::string* error) {
    // execute_copy submits every display copy. An extra flush here would
    // advance texture eviction every time a screenshot or hash is requested.
    if (image != display_.image) flush();
    vkQueueWaitIdle(host_.queue());
    Buffer readback;
    if (!create_buffer(VkDeviceSize{width} * height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, readback, error)) {
        destroy(readback);
        return false;
    }
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    alloc.commandPool = pool_;
    alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc.commandBufferCount = 1;
    if (!check(vkAllocateCommandBuffers(device_, &alloc, &cmd), "vkAllocateCommandBuffers", error)) {
        destroy(readback);
        return false;
    }
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &begin);
    if (layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) {
        transition(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT, layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                   VK_PIPELINE_STAGE_TRANSFER_BIT);
    }
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {width, height, 1};
    vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1, &region);
    // Make the copied texels visible to the host read of the mapped buffer.
    VkBufferMemoryBarrier host_read{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    host_read.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    host_read.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    host_read.srcQueueFamilyIndex = host_read.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    host_read.buffer = readback.buffer;
    host_read.size = VK_WHOLE_SIZE;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &host_read,
                         0, nullptr);
    if (layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) {
        transition(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, layout,
                   VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                   VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    }
    vkEndCommandBuffer(cmd);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    const bool ok = check(vkQueueSubmit(host_.queue(), 1, &submit, VK_NULL_HANDLE), "vkQueueSubmit", error);
    vkQueueWaitIdle(host_.queue());
    vkFreeCommandBuffers(device_, pool_, 1, &cmd);
    if (ok) rgba.assign(readback.mapped, readback.mapped + size_t{width} * height * 4);
    destroy(readback);
    return ok;
}

bool VkRenderer::read_display(std::vector<uint8_t>& rgba, std::string* error) {
    if (display_width_ == 0 || display_height_ == 0) {
        if (error) *error = "no frame has been copied to the display yet";
        return false;
    }
    if (!read_image(display_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, display_width_, display_height_, rgba,
                    error)) {
        return false;
    }
    // The video output has no alpha channel; the EFB alpha copied along with the colors is meaningless here.
    for (size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 255;
    return true;
}

bool VkRenderer::read_efb(std::vector<uint8_t>& rgba, std::string* error) {
    if (!initialized_) {
        if (error) *error = "the renderer is not initialized";
        return false;
    }
    if (samples_ == VK_SAMPLE_COUNT_1_BIT) {
        return read_image(efb_.color.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, efb_width(), efb_height(), rgba,
                          error);
    }
    // A multisampled EFB is read resolved, through a plain (unfiltered) copy.
    Image resolved;
    bool ok = create_image(efb_width(), efb_height(), 1, kColorFormat,
                           VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                           VK_IMAGE_ASPECT_COLOR_BIT, resolved, error) &&
              create_framebuffer(resolved, error);
    if (ok) {
        CopyParams params{};
        params.rect[2] = static_cast<int32_t>(efb_width()), params.rect[3] = static_cast<int32_t>(efb_height());
        params.filter0[3] = 64;
        params.filter1[3] = params.rect[3];
        params.scale[0] = static_cast<int32_t>(scale_);
        end_render_pass();
        run_copy(resolved, efb_width(), efb_height(), params, VK_IMAGE_LAYOUT_UNDEFINED,
                 VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        ok = read_image(resolved.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, efb_width(), efb_height(), rgba, error);
    }
    destroy(resolved);
    return ok;
}

bool VkRenderer::present(float aspect, std::string* error, bool* skipped, bool wait) {
    if (display_width_ == 0) return host_.present_clear(0, 0, 0, error, skipped, wait);
    return host_.present_image(display_.image, display_width_, display_height_, aspect, error, skipped, wait);
}

}  // namespace redshell::gx
