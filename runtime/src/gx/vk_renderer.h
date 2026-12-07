#pragma once

// Native Vulkan backend of the GX command processor. Draws go into an offscreen
// embedded frame buffer (EFB) through the TEV uber-shader; EFB copies become
// sampleable textures (GXCopyTex) or the display image (GXCopyDisp), which can be
// read back for captures or presented to the host window.

#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "gx/fifo.h"
#include "gx/tev.h"
#include "gx/xf.h"
#include "redshell/memory.h"
#include "redshell/vk_host.h"

namespace redshell::gx {

class VkRenderer final : public Backend {
public:
    struct Stats {
        uint64_t draws = 0;
        uint64_t triangles = 0;
        uint64_t skipped_draws = 0;
        uint64_t texture_decodes = 0;
        uint64_t texture_hits = 0;
        uint64_t texture_bytes = 0;
        uint64_t texture_formats[16] = {};  // decodes per GX texture format
        uint64_t efb_copies = 0;
        uint64_t efb_copy_samples = 0;  // texture lookups served by an EFB copy
        uint64_t display_copies = 0;
        uint64_t format_changes = 0;  // EFB contents reinterpreted between RGB8 and RGBA6
        uint64_t submits = 0;
        uint64_t pipelines = 0;
    };

    VkRenderer(VkHost& host, Memory& mem);
    ~VkRenderer() override;
    VkRenderer(const VkRenderer&) = delete;
    VkRenderer& operator=(const VkRenderer&) = delete;

    bool init(std::string* error);

    void draw(const Registers& regs, const DrawCall& call) override;
    void copy(const Registers& regs, uint32_t execute) override;
    void invalidate_textures() override;

    // Submits everything recorded so far.
    void flush();
    // The last display copy, as RGBA8 rows (display_width() x display_height()).
    bool read_display(std::vector<uint8_t>& rgba, std::string* error);
    // The EFB color buffer, as RGBA8 rows (kEfbWidth x kEfbHeight).
    bool read_efb(std::vector<uint8_t>& rgba, std::string* error);
    // Shows the last display copy in the host window at `aspect` (width / height).
    bool present(float aspect, std::string* error);

    uint32_t display_width() const { return display_width_; }
    uint32_t display_height() const { return display_height_; }
    const Stats& stats() const { return stats_; }
    size_t cached_textures() const { return textures_.size(); }

private:
    struct Buffer {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        uint8_t* mapped = nullptr;
        VkDeviceSize size = 0;
    };
    struct Image {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkFramebuffer framebuffer = VK_NULL_HANDLE;  // EFB copy targets only
        uint32_t width = 0, height = 0, levels = 1;
    };
    struct Frame {
        VkCommandBuffer upload = VK_NULL_HANDLE;
        VkCommandBuffer draw = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        bool pending = false;
        Buffer vertices, uniforms, staging;
        VkDeviceSize vertex_used = 0, uniform_used = 0, staging_used = 0;
        VkDescriptorSet uniform_set = VK_NULL_HANDLE;
        std::vector<VkDescriptorPool> pools;
        size_t pool_index = 0;
        std::unordered_map<uint64_t, VkDescriptorSet> texture_sets;
        std::vector<Buffer> retired_buffers;
        std::vector<Image> retired_images;
    };
    struct TextureKey {
        uint32_t address, width, height, format, levels, tlut_format;
        uint64_t tlut_hash;
        bool operator==(const TextureKey&) const = default;
    };
    struct TextureKeyHash {
        size_t operator()(const TextureKey& key) const;
    };
    struct CachedTexture {
        Image image;
        uint64_t hash = 0;
        uint64_t checked_frame = 0;
        uint64_t used_frame = 0;
    };
    struct EfbCopy {
        Image image;
        int32_t convert = kConvertNone;
        uint32_t marker = 0;
        bool sampled_layout = false;  // SHADER_READ_ONLY (else not yet written)
        uint64_t used_frame = 0;
    };
    struct Binding {
        VkImageView view;
        VkSampler sampler;
        int32_t convert;
        uint32_t width, height;  // as the texture registers declare it
    };
    // Push constants of the EFB copy shader (see copy_fragment_shader_source()).
    struct CopyParams {
        int32_t rect[4];
        int32_t mode[4];
        int32_t filter0[4];
        int32_t filter1[4];
    };

    bool create_buffer(VkDeviceSize size, VkBufferUsageFlags usage, Buffer& out, std::string* error);
    bool create_image(uint32_t width, uint32_t height, uint32_t levels, VkFormat format, VkImageUsageFlags usage,
                      VkImageAspectFlags aspect, Image& out, std::string* error);
    void destroy(Buffer& buffer);
    void destroy(Image& image);
    uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags flags) const;
    bool create_pipeline_layout(std::string* error);
    bool create_copy_pipeline(std::string* error);
    bool create_framebuffer(Image& image, std::string* error);
    // Renders an EFB copy into `target` (out_w x out_h at its origin), which is in
    // `from` layout and ends in `to`; the EFB must be outside a render pass.
    void run_copy(Image& target, uint32_t out_w, uint32_t out_h, const CopyParams& params, VkImageLayout from,
                  VkImageLayout to);
    // Reinterprets the EFB color bits when the pixel format switches between RGB8 and
    // RGBA6 (both 24 bits per pixel), as the hardware's EFB does.
    void sync_pixel_format(const Registers& regs);
    // Runs the copy shader over the EFB color (params.mode selects the rewrite) and
    // stores the result back inside `region`; the EFB must be outside a render pass.
    void rewrite_efb(const CopyParams& params, const VkRect2D& region);
    VkPipeline pipeline(const PipelineState& state);
    VkSampler sampler(uint32_t mode0, uint32_t mode1, uint32_t levels);
    VkDescriptorSet texture_set(const std::array<Binding, 8>& bindings);
    Binding bind_texture(const Registers& regs, int map);
    bool upload_texture(const TextureKey& key, const uint8_t* tlut, CachedTexture& entry);
    // Copies `size` bytes into the frame's staging buffer (or a dedicated one); returns its buffer/offset.
    uint8_t* stage(VkDeviceSize size, VkBuffer* buffer, VkDeviceSize* offset);

    void begin_frame();
    void ensure_render_pass();
    void end_render_pass();
    void transition(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect, VkImageLayout from,
                    VkImageLayout to, VkAccessFlags src_access, VkAccessFlags dst_access, VkPipelineStageFlags src_stage,
                    VkPipelineStageFlags dst_stage, uint32_t levels = 1);
    bool read_image(VkImage image, VkImageLayout layout, uint32_t width, uint32_t height,
                    std::vector<uint8_t>& rgba, std::string* error);

    VkHost& host_;
    Memory& mem_;
    VkDevice device_ = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memory_properties_{};
    VkDeviceSize uniform_alignment_ = 256;
    float max_lod_bias_ = 0.0f;
    VkCommandPool pool_ = VK_NULL_HANDLE;

    Image efb_color_, efb_depth_, display_, dummy_;
    Image efb_scratch_;  // target of format reinterpretation, copied back into the EFB
    uint32_t efb_format_ = UINT32_MAX;  // pixel format the EFB color data is in (unknown at first)
    VkRenderPass render_pass_ = VK_NULL_HANDLE;
    VkFramebuffer framebuffer_ = VK_NULL_HANDLE;
    VkShaderModule vertex_shader_ = VK_NULL_HANDLE;
    std::array<VkShaderModule, 2> fragment_shaders_{};  // without and with z textures
    VkShaderModule copy_vertex_shader_ = VK_NULL_HANDLE, copy_fragment_shader_ = VK_NULL_HANDLE;
    VkRenderPass copy_pass_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout copy_set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout copy_layout_ = VK_NULL_HANDLE;
    VkPipeline copy_pipeline_ = VK_NULL_HANDLE;
    VkDescriptorPool copy_pool_ = VK_NULL_HANDLE;
    VkDescriptorSet copy_set_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout uniform_layout_ = VK_NULL_HANDLE, texture_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout pipeline_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool uniform_pool_ = VK_NULL_HANDLE;
    std::unordered_map<PipelineState, VkPipeline, PipelineStateHash> pipelines_;
    std::unordered_map<uint64_t, VkSampler> samplers_;
    VkSampler default_sampler_ = VK_NULL_HANDLE;
    bool pipeline_failure_reported_ = false;
    std::unordered_map<TextureKey, CachedTexture, TextureKeyHash> textures_;
    std::unordered_map<uint32_t, EfbCopy> efb_copies_;  // by physical destination address

    std::array<Frame, 2> frames_;
    size_t frame_index_ = 0;
    uint64_t frame_counter_ = 1;
    bool in_render_pass_ = false;
    bool initialized_ = false;
    uint32_t next_marker_ = 1;

    // Per-draw state already bound in the current command buffer.
    VkPipeline bound_pipeline_ = VK_NULL_HANDLE;
    VkDescriptorSet bound_textures_ = VK_NULL_HANDLE;
    DrawUniforms last_uniforms_{};
    VkDeviceSize last_uniform_offset_ = VK_WHOLE_SIZE;

    uint32_t display_width_ = 0, display_height_ = 0;
    std::vector<OutputVertex> transformed_, triangles_;
    std::vector<uint8_t> decoded_;
    Stats stats_;
};

}  // namespace redshell::gx
