#pragma once

// Native Vulkan backend of the GX command processor. Draws go into an offscreen
// embedded frame buffer (EFB) through the TEV uber-shader; EFB copies become
// sampleable textures (GXCopyTex) or the display image (GXCopyDisp), which can be
// read back for captures or presented to the host window.
//
// The EFB, its copies and the display image are rendered at `scale` times the GX
// resolution. GX coordinates (viewport, scissor, copy rectangles) stay in GX pixels
// and are scaled where they reach Vulkan.
//
// With interpolation enabled every frame (the commands up to a display copy) is also
// recorded, and render_interpolated() replays the newest one with its 3D draws moved
// part of the way from the previous frame (see interpolator.h).

#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "gx/fifo.h"
#include "gx/interpolator.h"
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
        uint64_t recorded_frames = 0;       // frames complete for interpolation
        uint64_t interpolated_frames = 0;   // replays by render_interpolated()
        uint64_t interpolated_draws = 0;    // draws those replays moved
    };

    // `scale` (1-4) multiplies the EFB and display resolution.
    VkRenderer(VkHost& host, Memory& mem, uint32_t scale = 1);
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
    // The EFB color buffer, as RGBA8 rows (efb_width() x efb_height()).
    bool read_efb(std::vector<uint8_t>& rgba, std::string* error);
    // Shows the last display copy in the host window at `aspect` (width / height);
    // `skipped` as for VkHost::present_image().
    bool present(float aspect, std::string* error, bool* skipped = nullptr);

    // Records every frame from the next display copy on, for render_interpolated().
    void set_interpolation(bool enabled);
    enum class Interpolated {
        None,       // no recorded frame to replay (the display image holds the game's latest)
        Unchanged,  // nothing in the newest frame moves: the display image already shows it
        Rendered,   // the display image now shows the newest frame at `alpha`
    };
    // Replays the newest recorded frame into the display image with its 3D draws at
    // `alpha` between the previous frame (0) and it (1).
    Interpolated render_interpolated(float alpha);
    // Recorded frames completed so far (each display copy completes one).
    uint64_t recorded_frames() const { return stats_.recorded_frames; }

    uint32_t scale() const { return scale_; }
    uint32_t efb_width() const { return kEfbWidth * scale_; }
    uint32_t efb_height() const { return kEfbHeight * scale_; }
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
        int32_t scale[4];
    };
    // An EFB copy as the BP registers request it, in GX pixels.
    struct CopyCommand {
        CopyParams params{};  // rect and filter lines in GX pixels
        int32_t x = 0, y = 0;
        uint32_t w = 0, h = 0;
        uint32_t dest = 0;
        bool display = false, depth = false;
        uint32_t lines = 0;              // display copies: external frame buffer lines
        uint32_t out_w = 0, out_h = 0;   // texture copies: the texture size
        int32_t convert = kConvertNone;  // texture copies: how the texture is sampled
        bool clear_color = false, clear_alpha = false, clear_depth = false, no_alpha = false;
        uint8_t clear_rgba[4] = {};
        float clear_z = 0;
        // Recorded texture copies: replays redo it, because a later draw of the frame
        // samples it or an earlier copy of the frame to the same destination was redone.
        bool refresh_on_replay = false;
    };
    // The vertex shader's motion corrections (binding 1 of the uniform set).
    struct MotionBlock {
        int32_t enabled[4];
        float slots[kMotionSlots][16];
    };
    // One recorded draw: everything a replay binds, the vertices staying in the
    // recording's own buffers.
    struct DrawRecord {
        VkPipeline pipeline;
        std::array<Binding, 8> bindings;
        uint32_t uniforms;  // index into Recording::uniforms
        VkRect2D scissor;   // in target pixels
        VkBuffer vertex_buffer;
        VkDeviceSize vertex_offset;
        uint32_t vertex_count;
    };
    // The commands of one frame, in order: draws, EFB copies, pixel format changes.
    struct Recording {
        enum class Kind : uint8_t { Draw, Copy, Format };
        struct Command {
            Kind kind;
            uint32_t index;  // into draws (and motion), copies or formats
        };
        std::vector<Command> commands;
        std::vector<DrawRecord> draws;
        std::vector<DrawMotion> motion;
        std::vector<DrawUniforms> uniforms;
        std::vector<CopyCommand> copies;
        std::unordered_map<uint32_t, uint32_t> latest_copy;  // texture copy destination -> index in copies
        std::vector<uint32_t> formats;
        uint32_t initial_format = UINT32_MAX;
        std::vector<Buffer> vertex_chunks;  // kept between frames
        size_t chunk = 0;
        VkDeviceSize chunk_used = 0;
        std::vector<Image> keepalive;  // images retired while the recording may use them
        bool started = false;          // the guest has drawn or copied in this frame (recorded or not)
        // Its display copy clears color, alpha and depth: a replay starts from, and leaves
        // behind, the EFB the guest left wherever it is shown. Overscan drawn outside the
        // copied rectangle (608x456 of a 640x480 viewport, say) is drawn over again, but
        // nothing shows it.
        bool ends_cleared = false;
        bool valid = false;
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
    // Releases `image` once no submitted or recorded work can use it any more.
    void retire(const Image& image);
    // Room for `bytes` of vertices in the recording's buffers; nullptr when it is full.
    uint8_t* record_vertices(VkDeviceSize bytes, VkBuffer* buffer, VkDeviceSize* offset);
    // Records the motion data of a draw (key, matrices, bounds).
    DrawMotion draw_motion(const Registers& regs, const DrawCall& call, const PipelineState& state,
                           uint32_t bound_maps, const std::array<uint8_t, 64>& slot_of, uint32_t slots) const;
    // Writes `uniforms` (and the motion block, if any) for the next draw; false when full.
    bool push_uniforms(const DrawUniforms& uniforms, const MotionBlock* motion, uint32_t offsets[2]);
    // Binds and draws `vertex_count` vertices; the render pass must be active.
    void record_draw(VkPipeline pipeline, VkDescriptorSet textures, const uint32_t offsets[2], VkBuffer buffer,
                     VkDeviceSize offset, uint32_t vertex_count, const VkRect2D& scissor);
    CopyCommand decode_copy(const Registers& regs, uint32_t execute) const;
    // Runs an EFB copy; a replay renders into existing targets only and leaves guest memory alone.
    void execute_copy(const CopyCommand& copy, bool replay);
    void apply_pixel_format(uint32_t format);
    // A draw of the frame being recorded samples the texture copy at `address`.
    void mark_copy_sampled(uint32_t address);
    // Ends the current recording (at a display copy) and starts the next one.
    void finish_recording();
    VkRect2D scaled(int32_t x, int32_t y, uint32_t w, uint32_t h) const;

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
    uint32_t scale_ = 1;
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

    // Frames in flight: flush() waits for the submission kFrameSlots back before reusing a slot.
    static constexpr size_t kFrameSlots = 2;
    std::array<Frame, kFrameSlots> frames_;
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
    VkDeviceSize motion_bytes_ = 0;  // aligned size of a MotionBlock (an identity one leads each frame)

    // Interpolation: frames are recorded in turn into three slots: the newest complete
    // frame (replayed), the one before it (motion only) and the one being recorded.
    // A slot is recorded into again kRecordingSlots - 1 display copies (each a flush)
    // after the last replay that read its vertex chunks; the GPU must have finished that
    // replay by then, which takes kFrameSlots - 1 flushes.
    static constexpr size_t kRecordingSlots = 3;
    static_assert(kRecordingSlots >= 3 && kRecordingSlots >= kFrameSlots,
                  "recorded vertex chunks would be overwritten while the GPU may still read them");
    bool interpolation_ = false;
    bool replaying_ = false;
    std::array<Recording, kRecordingSlots> recordings_;
    size_t recording_ = 0;  // the slot being recorded; the newest is the one before it, then the previous
    std::vector<int32_t> matches_;  // newest frame's draws -> previous frame's
    MotionPlan plan_;
    float shown_alpha_ = 1.0f;  // the display image holds the newest frame at this alpha

    std::vector<OutputVertex> transformed_, triangles_;
    std::vector<uint8_t> decoded_;
    Stats stats_;
};

}  // namespace redshell::gx
