#pragma once

// The GX command processor: decodes the FIFO command stream (CP, XF and BP
// register loads, indexed XF loads, display list calls and primitives) the
// guest writes through the write-gather pipe, keeps the register state and
// hands decoded draws and EFB copies to a backend.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "gx/regs.h"
#include "redshell/memory.h"

namespace redshell::gx {

// One vertex as the vertex loader produces it, before transformation.
struct VertexInput {
    float position[3];
    float normal[3][3];  // normal, then NBT's binormal T and B (emboss s and t)
    uint8_t color[2][4];  // RGBA
    float tex[8][2];
    uint8_t position_matrix;
    uint8_t tex_matrix[8];
};

// How one vertex attribute is stored, from the vertex descriptor and a VAT.
struct VertexAttr {
    enum Type : uint8_t { kNone = 0, kDirect = 1, kIndex8 = 2, kIndex16 = 3 };
    static constexpr uint32_t kComponentSize[8] = {1, 1, 2, 2, 4, 4, 4, 4};  // u8, s8, u16, s16, f32 (5-7 invalid)

    uint8_t type = kNone;
    uint8_t format = 0;
    uint8_t count = 0;  // components
    float scale = 1.0f;

    uint32_t direct_size() const { return count * kComponentSize[format]; }
    uint32_t index_size() const { return type == kIndex8 ? 1 : 2; }
};

// The vertex descriptor and one VAT decoded: what a vertex holds and how.
struct VertexFormat {
    bool position_matrix = false;
    bool tex_matrix[8] = {};
    VertexAttr position, normal, color[2], tex[8];
    bool normal_index3 = false;
    uint32_t size = 0;
};

// Which attributes a draw's vertices carry (from the vertex descriptor).
struct VertexAttributes {
    bool position_matrix = false;
    bool tex_matrix[8] = {};
    bool normal = false;
    bool nbt = false;
    bool color[2] = {};
    bool tex[8] = {};
};

struct DrawCall {
    Primitive primitive = Primitive::Triangles;
    int vat = 0;
    VertexAttributes attributes;
    std::span<const VertexInput> vertices;
};

class Backend {
public:
    virtual ~Backend() = default;
    virtual void draw(const Registers& regs, const DrawCall& call) = 0;
    // BP 0x52: copy the EFB to a texture or the external frame buffer (and maybe clear it).
    virtual void copy(const Registers& regs, uint32_t execute) = 0;
    // BP 0x66 (GXInvalidateTexAll) or a TLUT load: cached textures may be stale.
    virtual void invalidate_textures() {}
};

class CommandProcessor {
public:
    struct Stats {
        uint64_t commands = 0;
        uint64_t draws = 0;
        uint64_t vertices = 0;
        uint64_t display_lists = 0;
        uint64_t cp_loads = 0;
        uint64_t xf_loads = 0;
        uint64_t indexed_xf_loads = 0;
        uint64_t bp_loads = 0;
        uint64_t tlut_loads = 0;
        uint64_t copies = 0;
        uint64_t unknown_opcodes = 0;
        uint8_t last_unknown_opcode = 0;
    };

    CommandProcessor(Memory& mem, Backend* backend) : mem_(mem), backend_(backend) {}

    // Executes every complete command at the start of `bytes`; returns how many bytes
    // were consumed. A trailing partial command is left for the next call.
    size_t run(std::span<const uint8_t> bytes);
    // Executes a display list in guest memory (the 0x40 command).
    void call_display_list(uint32_t address, uint32_t size);

    // The vertex descriptor and VATs change only through CP loads (decoded formats are cached).
    const Registers& regs() const { return regs_; }
    const Stats& stats() const { return stats_; }
    void set_backend(Backend* backend) { backend_ = backend; }

    // Bytes per vertex for vertex format `vat` under the current descriptor.
    uint32_t vertex_size(int vat);

private:
    // Executes one command; returns its size, or 0 if `bytes` does not hold all of it.
    size_t command(std::span<const uint8_t> bytes, int depth);
    void run_list(std::span<const uint8_t> bytes, int depth);
    void call_list(uint32_t address, uint32_t size, int depth);
    void load_cp(uint8_t reg, uint32_t value);
    void load_xf(uint32_t address, const uint8_t* words, uint32_t count);
    void load_xf_indexed(int array, uint32_t word);
    void load_bp(uint32_t word);
    void draw(uint8_t opcode, const uint8_t* data, uint32_t count);
    // Vertex format `vat`, decoded again only after a CP load changed it (every primitive
    // command needs it, and they far outnumber those loads).
    const VertexFormat& format(int vat);

    Memory& mem_;
    Backend* backend_;
    Registers regs_;
    Stats stats_;
    uint32_t bp_mask_ = 0xFFFFFF;
    std::vector<VertexInput> vertices_;
    std::array<VertexFormat, 8> formats_{};
    uint8_t formats_valid_ = 0;  // a bit per VAT
};

}  // namespace redshell::gx
