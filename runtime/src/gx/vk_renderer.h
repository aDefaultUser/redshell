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
//
// Texture copies stay on the GPU: guest memory at their destination only gets a marker
// that later texture loads recognize. With RenderOptions::copy_readback they are also
// written there in their texture format, for games that read them on the CPU.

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

// Enhancements over the console's picture; the defaults render exactly as GX does.
struct RenderOptions {
    uint32_t anisotropy = 1;  // anisotropic filtering of mipmapped textures (1: off), up to the device's limit
    uint32_t msaa = 1;        // EFB samples per pixel: 1, 2 or 4 (lowered to what the device supports)
    bool copy_filter = true;  // above 1x, display copies keep the copy filter's vertical (deflicker) blur
    // Texture copies (GXCopyTex) also write their texels, at 1x, to guest memory as the
    // console does. Each one waits for the GPU, so this is off unless a game needs it.
    bool copy_readback = false;
};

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
        uint64_t copy_readbacks = 0;    // texture copies written to guest memory
        uint64_t display_copies = 0;
        uint64_t format_changes = 0;  // EFB contents reinterpreted between RGB8 and RGBA6
        uint64_t submits = 0;
        uint64_t pipelines = 0;
        uint64_t recorded_frames = 0;       // frames complete for interpolation
        uint64_t interpolated_frames = 0;   // replays by render_interpolated()
        uint64_t interpolated_draws = 0;    // draws those replays moved
        uint64_t preserved_starts = 0;      // frames whose EFB beyond the starting clear was kept
    };

    // `scale` (1-4) multiplies the EFB and display resolution.
    VkRenderer(VkHost& host, Memory& mem, uint32_t scale = 1, const RenderOptions& options = {});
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
    // `skipped` and `wait` as for VkHost::present_image().
    bool present(float aspect, std::string* error, bool* skipped = nullptr, bool wait = true);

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
    // Whether another replay would run without waiting on the GPU: the last replay and the
    // frame slot a replay's closing flush() reuses have both finished, and the replay fits
    // in the current frame's uniform buffer (so it flushes only at its end).
    bool replay_finished() const;

    uint32_t scale() const { return scale_; }
    // The anisotropic filtering and EFB samples in use (known after init()).
    uint32_t anisotropy() const { return static_cast<uint32_t>(anisotropy_); }
    uint32_t msaa() const { return static_cast<uint32_t>(samples_); }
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
        VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    };
    struct Frame {
        VkCommandBuffer upload = VK_NULL_HANDLE;
        VkCommandBuffer draw = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        bool pending = false;
        uint64_t serial = 0;  // of the last submission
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
        // The recording (recording_serial_) that last sampled it from an earlier frame: a
        // replay of it samples this image, so copies made meanwhile go to a new one.
        uint64_t pinned_serial = 0;
        // Written back to guest memory (copy_readback): instead of the marker, the hash of
        // the tile rows written, `stride` bytes apart (rows outside RAM were skipped).
        bool written_back = false;
        uint32_t row_bytes = 0, rows = 0, stride = 0;
        uint64_t hash = 0;
        uint64_t checked_frame = 0;  // the hash matched as of this frame
    };
    struct Binding {
        VkImageView view;
        VkSampler sampler;
        int32_t convert;
        uint32_t width, height;  // as the texture registers declare it
        int32_t copy = -1;  // the texture copy of the recorded frame it samples, or -1
    };
    // An embedded frame buffer. The guest draws into one; replays draw into another, so
    // they can run while the guest draws its next frame.
    // Format reinterpretations render the color into the spare color and swap the two, so
    // each color comes with its framebuffer and copy set. (Masked clears draw straight
    // into the color through fill_pipelines_.)
    struct Efb {
        Image color, depth;
        Image spare;
        VkFramebuffer framebuffer = VK_NULL_HANDLE, spare_framebuffer = VK_NULL_HANDLE;
        VkDescriptorSet copy_set = VK_NULL_HANDLE, spare_copy_set = VK_NULL_HANDLE;  // color and depth to copy from
        uint32_t format = UINT32_MAX;  // pixel format the color data is in (unknown at first)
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
        uint32_t format = 0;             // texture copies: the copy format
        uint32_t stride = 0;             // texture copies: bytes from one row of tiles to the next
        bool clear_color = false, clear_alpha = false, clear_depth = false, no_alpha = false;
        uint8_t clear_rgba[4] = {};
        float clear_z = 0;
        // Recorded texture copies: replays redo it (into a target of their own), because a
        // later draw of the frame samples it.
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
        // The display copy that ended the frame before, whose clear started this one. When
        // it cleared color, alpha and depth over the rectangle this frame's display copy
        // shows, a replay starts from an EFB cleared the same way. Overscan drawn outside
        // the copied rectangle (608x456 of a 640x480 viewport, say) is drawn over again,
        // but nothing shows it.
        CopyCommand start;
        // The EFB beyond what `start` cleared, kept for replays when the frame reads it
        // (see preserve_start()): an index into starts_, or -1, and the target pixel
        // rectangles kept (the whole EFB when `start` did not clear it all).
        int32_t start_snapshot = -1;
        std::array<VkRect2D, 4> start_rects{};
        uint32_t start_rect_count = 0;
        // Replays need the EFB as the frame began beyond `start`'s clear: it cleared less
        // than color, alpha and depth, or a copy the replays redo reads outside it.
        bool needs_start = false;
        bool valid = false;
        uint64_t read_serial = 0;  // the last submission that drew from its vertex chunks
    };

    bool create_buffer(VkDeviceSize size, VkBufferUsageFlags usage, Buffer& out, std::string* error);
    bool create_image(uint32_t width, uint32_t height, uint32_t levels, VkFormat format, VkImageUsageFlags usage,
                      VkImageAspectFlags aspect, Image& out, std::string* error,
                      VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT);
    void destroy(Buffer& buffer);
    void destroy(Image& image);
    uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags flags) const;
    bool create_pipeline_layout(std::string* error);
    bool create_copy_pipeline(std::string* error);
    bool create_copy_pass(VkSampleCountFlagBits samples, VkShaderModule fragment, VkRenderPass* pass,
                          VkPipeline* pipeline, std::string* error);
    // A pipeline drawing the copy vertex shader's full-screen triangle with `fragment`.
    bool create_screen_pipeline(VkRenderPass pass, VkSampleCountFlagBits samples, VkShaderModule fragment,
                                VkColorComponentFlags write_mask, VkPipeline* pipeline, std::string* error);
    bool create_framebuffer(Image& image, std::string* error);
    bool create_efb(Efb& efb, std::string* error);
    // The copy target of replays redoing texture copy `copy` (made on first use).
    EfbCopy* replay_copy(const CopyCommand& copy);
    // Renders an EFB copy into `target` (out_w x out_h at its origin), which is in
    // `from` layout and ends in `to`; the EFB must be outside a render pass.
    void run_copy(Image& target, uint32_t out_w, uint32_t out_h, const CopyParams& params, VkImageLayout from,
                  VkImageLayout to);
    // Reinterprets the EFB color bits when the pixel format switches between RGB8 and
    // RGBA6 (both 24 bits per pixel), as the hardware's EFB does.
    void sync_pixel_format(const Registers& regs);
    // Runs the copy shader over the whole target EFB's color (params.mode selects the
    // reinterpretation) into the spare color, which becomes the color; the EFB must be
    // outside a render pass.
    void rewrite_efb(const CopyParams& params);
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
    // Writes `uniforms` for the next draw (unless the last draw had the same) and returns
    // their offset; false when the frame's uniform buffer is full.
    bool push_uniforms(const DrawUniforms& uniforms, uint32_t* offset);
    // Matches the newest recording's draws to the previous one's and plans the replays of
    // the newest frame: everything they do the same way at any alpha.
    void prepare_replay();
    // Writes the motion blocks of the plan's corrections; returns the offset of the first,
    // or false when the frame's uniform buffer has no room for them.
    bool push_motion(VkDeviceSize* offset);
    // Draws `vertex_count` vertices at `offset` in `buffer`. Consecutive draws with the
    // same state whose vertices follow each other are merged into one vkCmdDraw, which
    // submit_draw() records (before anything else touches the command buffer).
    void record_draw(VkPipeline pipeline, VkDescriptorSet textures, const uint32_t offsets[2], VkBuffer buffer,
                     VkDeviceSize offset, uint32_t vertex_count, const VkRect2D& scissor);
    void submit_draw();
    CopyCommand decode_copy(const Registers& regs, uint32_t execute) const;
    // Runs an EFB copy; a replay renders into existing targets only and leaves guest memory alone.
    void execute_copy(const CopyCommand& copy, bool replay);
    void apply_pixel_format(uint32_t format);
    // A draw of the frame being recorded samples the texture copy at `address`; returns
    // the index of that copy in the recording, or -1 when the frame has not made it.
    int32_t mark_copy_sampled(uint32_t address);
    // Ends the current recording at `display`, its display copy, and starts the next one.
    void finish_recording(const CopyCommand& display);
    // Whether replays of `r` read EFB contents its starting clear did not set.
    bool reads_beyond_start(const Recording& r) const;
    // The target pixel rectangles of the EFB a frame starting at `start` did not clear.
    uint32_t start_rects(const CopyCommand& start, std::array<VkRect2D, 4>& rects) const;
    // Copies the guest EFB's color and depth in `r.start_rects` into a snapshot, as the
    // frame `r` begins; replays of it copy them back into the replay EFB.
    void preserve_start(Recording& r);
    void restore_start(const Recording& r);
    // Texture copy readback: renders `c` again at 1x and reads it into readback_buffer_
    // (before its clear), then once the GPU has finished, writes it to guest memory.
    bool record_readback(const CopyCommand& c, const CopyParams& params);
    void write_back(const CopyCommand& c, EfbCopy& target);
    // Whether the guest has left the destination of `copy` (at `address`) alone.
    bool copy_intact(EfbCopy& copy, uint32_t address);
    uint64_t written_hash(const EfbCopy& copy, uint32_t address) const;
    VkRect2D scaled(int32_t x, int32_t y, uint32_t w, uint32_t h) const;

    void begin_frame();
    // Waits until the GPU has finished submission `serial` (already submitted).
    void wait_for_submission(uint64_t serial);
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
    RenderOptions options_;
    float anisotropy_ = 1.0f;
    VkSampleCountFlagBits samples_ = VK_SAMPLE_COUNT_1_BIT;
    VkDevice device_ = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memory_properties_{};
    VkDeviceSize uniform_alignment_ = 256;
    float max_lod_bias_ = 0.0f;
    VkCommandPool pool_ = VK_NULL_HANDLE;

    Efb efb_, replay_efb_;
    // The EFB beyond the starting clears of the two newest recordings (by their serial's
    // parity), multisampled like it; made when a frame first needs one.
    struct StartSnapshot {
        Image color, depth;
    };
    std::array<StartSnapshot, 2> starts_;
    // Recordings left that keep their start, counting down from the last that needed it.
    uint32_t preserve_frames_ = 0;
    // Texture copy readback: a 1x copy target and the host buffer it is read into.
    Image readback_image_;
    Buffer readback_buffer_;
    std::vector<uint8_t> readback_texels_, readback_tiles_;
    Efb* target_ = &efb_;  // where draws and copies go: the guest's EFB, or the replay one
    Image display_, dummy_;
    VkRenderPass render_pass_ = VK_NULL_HANDLE;
    VkShaderModule vertex_shader_ = VK_NULL_HANDLE;
    // By z textures (without, with), then alpha test (without, with).
    std::array<std::array<VkShaderModule, 2>, 2> fragment_shaders_{};
    VkShaderModule copy_vertex_shader_ = VK_NULL_HANDLE, copy_fragment_shader_ = VK_NULL_HANDLE;
    // With MSAA, EFB rewrites render each sample of the multisampled spare color.
    VkShaderModule copy_sample_shader_ = VK_NULL_HANDLE;
    VkRenderPass copy_pass_ = VK_NULL_HANDLE, copy_sample_pass_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout copy_set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout copy_layout_ = VK_NULL_HANDLE;
    VkPipeline copy_pipeline_ = VK_NULL_HANDLE, copy_sample_pipeline_ = VK_NULL_HANDLE;
    // Copy clears of only the color or only the alpha: draw the clear color into the EFB
    // through a write mask of RGB (0) or A (1).
    VkShaderModule fill_shader_ = VK_NULL_HANDLE;
    std::array<VkPipeline, 2> fill_pipelines_{};
    VkDescriptorPool copy_pool_ = VK_NULL_HANDLE;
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
    static constexpr size_t kFrameSlots = 3;
    std::array<Frame, kFrameSlots> frames_;
    size_t frame_index_ = 0;
    uint64_t submissions_ = 0;
    // The frame slot and serial of the submission that ended the last replay.
    size_t replay_slot_ = 0;
    uint64_t replay_serial_ = 0;
    uint64_t frame_counter_ = 1;
    bool in_render_pass_ = false;
    bool initialized_ = false;
    uint32_t next_marker_ = 1;

    // The draw waiting to be merged with the next one (see record_draw()).
    struct PendingDraw {
        VkPipeline pipeline;
        VkDescriptorSet textures;
        uint32_t offsets[2];
        VkBuffer buffer;
        uint32_t first_vertex, vertex_count;
        VkRect2D scissor;
    };
    PendingDraw pending_{};
    bool has_pending_ = false;
    // Per-draw state already bound in the current render pass instance.
    VkPipeline bound_pipeline_ = VK_NULL_HANDLE;
    VkDescriptorSet bound_textures_ = VK_NULL_HANDLE;
    VkBuffer bound_vertices_ = VK_NULL_HANDLE;
    uint32_t bound_offsets_[2] = {};
    bool uniforms_bound_ = false;
    VkRect2D bound_scissor_{};
    DrawUniforms last_uniforms_{};
    VkDeviceSize last_uniform_offset_ = VK_WHOLE_SIZE;

    uint32_t display_width_ = 0, display_height_ = 0;
    VkDeviceSize motion_bytes_ = 0;  // aligned size of a MotionBlock (an identity one leads each frame)

    // Interpolation: frames are recorded in turn into three slots: the newest complete
    // frame (replayed), the one before it (motion only) and the one being recorded.
    // Recording into a slot again waits for the last submission that read its vertex chunks.
    static constexpr size_t kRecordingSlots = 3;
    bool interpolation_ = false;
    bool replaying_ = false;
    std::array<Recording, kRecordingSlots> recordings_;
    size_t recording_ = 0;  // the slot being recorded; the newest is the one before it, then the previous
    uint64_t recording_serial_ = 1;  // of the recording being made (one per display copy)
    // A step of a replay of the newest frame: a run of draws that go out as one (same
    // state and motion, vertices one after the other), an EFB copy or a format change.
    struct ReplayStep {
        Recording::Kind kind;
        uint32_t index;         // the run's first draw, or the copy or format
        uint32_t vertex_count;  // draws: of the whole run
        uint32_t bindings;      // draws: index into replay_bindings_
        int32_t motion;         // draws: motion block (plan_.first / kMotionSlots), or -1
    };
    bool replay_ready_ = false;  // prepare_replay() has run for the newest recording
    std::vector<int32_t> matches_;  // newest frame's draws -> previous frame's
    MotionPlan plan_;
    std::vector<ReplayStep> replay_steps_;
    // Distinct texture bindings of the replay steps; texture copies the replay redoes are
    // sampled from its own copies of them.
    std::vector<std::array<Binding, 8>> replay_bindings_;
    std::unordered_map<uint64_t, EfbCopy> replay_copies_;  // by destination and size
    // Per replay and frame slot: where each recorded uniform block and texture set went.
    std::vector<uint32_t> replay_uniforms_;
    std::vector<VkDescriptorSet> replay_sets_;
    float shown_alpha_ = 1.0f;  // the display image holds the newest frame at this alpha

    std::vector<OutputVertex> transformed_, triangles_;
    std::vector<uint8_t> decoded_;
    Stats stats_;
};

}  // namespace redshell::gx
