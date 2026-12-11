// The GX command processor: register loads, display lists and the vertex loader,
// fed hand-assembled command streams like the ones the SDK writes to the gather pipe.
#include <gtest/gtest.h>

#include <bit>
#include <cstdint>
#include <cstring>
#include <vector>

#include "gx/fifo.h"
#include "gx/xf.h"

using namespace redshell;
using namespace redshell::gx;

namespace {

class Stream {
public:
    Stream& u8(uint8_t v) {
        bytes.push_back(v);
        return *this;
    }
    Stream& u16(uint16_t v) { return u8(static_cast<uint8_t>(v >> 8)).u8(static_cast<uint8_t>(v)); }
    Stream& u32(uint32_t v) { return u16(static_cast<uint16_t>(v >> 16)).u16(static_cast<uint16_t>(v)); }
    Stream& f32(float v) {
        uint32_t bits;
        std::memcpy(&bits, &v, 4);
        return u32(bits);
    }
    Stream& cp(uint8_t reg, uint32_t value) { return u8(0x08).u8(reg).u32(value); }
    Stream& bp(uint8_t reg, uint32_t value) { return u8(0x61).u32(uint32_t{reg} << 24 | (value & 0xFFFFFF)); }
    Stream& xf(uint16_t address, std::initializer_list<uint32_t> values) {
        u8(0x10).u16(static_cast<uint16_t>(values.size() - 1)).u16(address);
        for (uint32_t v : values) u32(v);
        return *this;
    }

    std::vector<uint8_t> bytes;
};

struct RecordedDraw {
    Primitive primitive;
    VertexAttributes attributes;
    std::vector<VertexInput> vertices;
};

class RecordingBackend : public Backend {
public:
    void draw(const Registers&, const DrawCall& call) override {
        draws.push_back({call.primitive, call.attributes, {call.vertices.begin(), call.vertices.end()}});
    }
    void copy(const Registers&, uint32_t execute) override { copies.push_back(execute); }
    void invalidate_textures() override { ++invalidations; }

    std::vector<RecordedDraw> draws;
    std::vector<uint32_t> copies;
    int invalidations = 0;
};

class GxFifo : public ::testing::Test {
protected:
    size_t run(const Stream& s) { return processor.run(s.bytes); }

    Memory mem;
    RecordingBackend backend;
    CommandProcessor processor{mem, &backend};
};

}  // namespace

TEST_F(GxFifo, LoadsCpXfAndBpRegisters) {
    Stream s;
    s.cp(cp::kVcdLo, 0x1234).cp(cp::kVatB + 3, 0xABCD).cp(cp::kArrayStride + 2, 0x1FF);
    s.xf(0x0004, {0x3F800000, 0x40000000});      // matrix memory
    s.xf(xf::kRegBase + xf::kNumColors, {2});    // a register
    s.u8(0x00).u8(0x48);                         // NOP, invalidate vertex cache
    s.bp(bp::kGenMode, 0x123456);
    s.bp(bp::kMask, 0x0000FF).bp(bp::kGenMode, 0xABCDEF);  // masked write keeps the upper bits
    s.bp(bp::kGenMode + 1, 0x000001);  // the mask applied to one write only
    s.bp(bp::kTevRegister0, 0x800011).bp(bp::kTevRegister0, 0x000022);  // konst, then color bank
    ASSERT_EQ(run(s), s.bytes.size());

    const Registers& r = processor.regs();
    EXPECT_EQ(r.vcd_lo, 0x1234u);
    EXPECT_EQ(r.vat_b[3], 0xABCDu);
    EXPECT_EQ(r.array_stride[2], 0xFFu);
    EXPECT_FLOAT_EQ(r.xf_float(4), 1.0f);
    EXPECT_FLOAT_EQ(r.xf_float(5), 2.0f);
    EXPECT_EQ(r.xf[xf::kNumColors], 2u);
    EXPECT_EQ(r.bp[bp::kGenMode], 0x1234EFu);
    EXPECT_EQ(r.bp[bp::kGenMode + 1], 1u);
    EXPECT_EQ(r.tev_konst[0], 0x800011u);
    EXPECT_EQ(r.tev_color[0], 0x000022u);
    EXPECT_EQ(processor.stats().cp_loads, 3u);
    EXPECT_EQ(processor.stats().xf_loads, 2u);
    EXPECT_EQ(processor.stats().unknown_opcodes, 0u);
}

TEST_F(GxFifo, LeavesAnIncompleteCommandForTheNextRun) {
    Stream s;
    s.bp(bp::kGenMode, 1);
    s.u8(0x61).u8(0x00);  // a BP load cut short
    EXPECT_EQ(run(s), 5u);
    Stream unknown;
    unknown.u8(0xC5).bp(bp::kGenMode, 7);
    EXPECT_EQ(run(unknown), unknown.bytes.size());
    EXPECT_EQ(processor.stats().unknown_opcodes, 1u);
    EXPECT_EQ(processor.regs().bp[bp::kGenMode], 7u);
}

TEST_F(GxFifo, DecodesDirectFixedPointPositionsAndColors) {
    Stream s;
    // Position direct, color 0 direct; s16 xyz with 4 fractional bits, RGBA8888 color.
    s.cp(cp::kVcdLo, 1u << 9 | 1u << 13).cp(cp::kVcdHi, 0);
    s.cp(cp::kVatA, 1u | 3u << 1 | 4u << 4 | 1u << 13 | 5u << 14);
    s.cp(cp::kMatIndexA, 6);  // position matrix 6 for vertices without their own index
    s.u8(0x90).u16(3);  // triangles, VAT 0, 3 vertices
    const int16_t coords[3][3] = {{16, -32, 8}, {160, 0, -16}, {0, 48, 0}};
    for (const auto& c : coords) {
        for (int16_t v : c) s.u16(static_cast<uint16_t>(v));
        s.u32(0x11223344);
    }
    ASSERT_EQ(run(s), s.bytes.size());
    EXPECT_EQ(processor.vertex_size(0), 10u);
    ASSERT_EQ(backend.draws.size(), 1u);
    const RecordedDraw& draw = backend.draws[0];
    EXPECT_EQ(draw.primitive, Primitive::Triangles);
    EXPECT_TRUE(draw.attributes.color[0]);
    EXPECT_FALSE(draw.attributes.color[1]);
    ASSERT_EQ(draw.vertices.size(), 3u);
    EXPECT_FLOAT_EQ(draw.vertices[0].position[0], 1.0f);
    EXPECT_FLOAT_EQ(draw.vertices[0].position[1], -2.0f);
    EXPECT_FLOAT_EQ(draw.vertices[0].position[2], 0.5f);
    EXPECT_FLOAT_EQ(draw.vertices[1].position[0], 10.0f);
    EXPECT_FLOAT_EQ(draw.vertices[2].position[1], 3.0f);
    EXPECT_EQ(draw.vertices[1].color[0][0], 0x11);
    EXPECT_EQ(draw.vertices[1].color[0][3], 0x44);
    EXPECT_EQ(draw.vertices[2].position_matrix, 6);
}

TEST_F(GxFifo, VertexFormatsFollowLaterDescriptorAndVatLoads) {
    Stream s;
    // Direct float xyz positions in VAT 0 and VAT 1, s16 with 8 fractional bits in VAT 1.
    s.cp(cp::kVcdLo, 1u << 9).cp(cp::kVcdHi, 0);
    s.cp(cp::kVatA, 1u | 4u << 1).cp(cp::kVatA + 1, 1u | 3u << 1 | 8u << 4);
    s.u8(0xB8).u16(1).f32(1).f32(2).f32(3);  // points, VAT 0
    s.u8(0xB9).u16(1).u16(0x0100).u16(0x0200).u16(0x0300);  // VAT 1
    // VAT 0 changes to s16 / 2; then the descriptor adds a direct RGBA8888 color.
    s.cp(cp::kVatA, 1u | 3u << 1 | 1u << 4 | 1u << 13 | 5u << 14);
    s.u8(0xB8).u16(1).u16(2).u16(4).u16(6);
    s.cp(cp::kVcdLo, 1u << 9 | 1u << 13);
    s.u8(0xB8).u16(1).u16(2).u16(4).u16(6).u32(0x11223344);
    ASSERT_EQ(run(s), s.bytes.size());
    ASSERT_EQ(backend.draws.size(), 4u);
    EXPECT_FLOAT_EQ(backend.draws[0].vertices[0].position[2], 3.0f);
    EXPECT_FLOAT_EQ(backend.draws[1].vertices[0].position[2], 3.0f);
    EXPECT_FLOAT_EQ(backend.draws[2].vertices[0].position[2], 3.0f);
    EXPECT_FALSE(backend.draws[2].attributes.color[0]);
    EXPECT_FLOAT_EQ(backend.draws[3].vertices[0].position[2], 3.0f);
    EXPECT_TRUE(backend.draws[3].attributes.color[0]);
    EXPECT_EQ(backend.draws[3].vertices[0].color[0][0], 0x11);
    EXPECT_EQ(processor.vertex_size(0), 10u);
}

TEST_F(GxFifo, ReadsIndexedAttributesFromGuestArrays) {
    // Float xyz positions at 0x80100000, stride 12; RGB565 colors at 0x80100100, stride 2.
    constexpr uint32_t kPositions = 0x80100000, kColors = 0x80100100;
    const float positions[2][3] = {{1, 2, 3}, {-4, 5.5f, 6}};
    for (int i = 0; i < 2; ++i) {
        for (int k = 0; k < 3; ++k) mem.write32(kPositions + 12 * i + 4 * k, std::bit_cast<uint32_t>(positions[i][k]));
    }
    mem.write16(kColors + 2, 0xF800);

    Stream s;
    // Position matrix index in the vertex, position index16, color 0 index8, tex 0 direct u8 / 2.
    s.cp(cp::kVcdLo, 1u | 3u << 9 | 2u << 13).cp(cp::kVcdHi, 1);
    s.cp(cp::kVatA, 1u | 4u << 1 | 0u << 14 | 1u << 21 | 0u << 22 | 1u << 25);
    s.cp(cp::kArrayBase + cp::kArrayPosition, kPositions).cp(cp::kArrayStride + cp::kArrayPosition, 12);
    s.cp(cp::kArrayBase + cp::kArrayColor0, kColors).cp(cp::kArrayStride + cp::kArrayColor0, 2);
    s.u8(0xB8).u16(1);  // points
    s.u8(9).u16(1).u8(1).u8(3).u8(8);
    ASSERT_EQ(run(s), s.bytes.size());
    EXPECT_EQ(processor.vertex_size(0), 1u + 2 + 1 + 2);  // matrix, index16, index8, two u8
    ASSERT_EQ(backend.draws.size(), 1u);
    const VertexInput& v = backend.draws[0].vertices[0];
    EXPECT_EQ(backend.draws[0].primitive, Primitive::Points);
    EXPECT_EQ(v.position_matrix, 9);
    EXPECT_FLOAT_EQ(v.position[0], -4.0f);
    EXPECT_FLOAT_EQ(v.position[1], 5.5f);
    EXPECT_FLOAT_EQ(v.position[2], 6.0f);
    EXPECT_EQ(v.color[0][0], 255);
    EXPECT_EQ(v.color[0][1], 0);
    EXPECT_EQ(v.color[0][3], 255);
    EXPECT_FLOAT_EQ(v.tex[0][0], 1.5f);
    EXPECT_FLOAT_EQ(v.tex[0][1], 4.0f);
}

TEST_F(GxFifo, MasksPerVertexMatrixIndicesToSixBits) {
    Stream s;
    // Position matrix index and texture 0 matrix index in the vertex, position direct s8 xy.
    s.cp(cp::kVcdLo, 1u | 1u << 1 | 1u << 9).cp(cp::kVcdHi, 0);
    s.cp(cp::kVatA, 0u | 1u << 1);
    s.u8(0xB8).u16(1);  // points
    s.u8(0xC9).u8(0x7E).u8(1).u8(2);
    ASSERT_EQ(run(s), s.bytes.size());
    ASSERT_EQ(backend.draws.size(), 1u);
    const VertexInput& v = backend.draws[0].vertices[0];
    EXPECT_EQ(v.position_matrix, 0x09);
    EXPECT_EQ(v.tex_matrix[0], 0x3E);
}

TEST_F(GxFifo, ANonFiniteViewportCoversNoPixels) {
    Stream s;
    s.xf(xf::kRegBase + xf::kViewport, {std::bit_cast<uint32_t>(320.0f), std::bit_cast<uint32_t>(-264.0f), 0,
                                        0x7FC00000u /* NaN */, std::bit_cast<uint32_t>(342.0f + 264), 0});
    ASSERT_EQ(run(s), s.bytes.size());
    EXPECT_TRUE(viewport_rect(processor.regs()).empty());
    Stream inf;
    inf.xf(xf::kRegBase + xf::kViewport, {0x7F800000u /* +inf */, std::bit_cast<uint32_t>(264.0f), 0,
                                          std::bit_cast<uint32_t>(342.0f + 320), std::bit_cast<uint32_t>(342.0f + 264),
                                          0});
    ASSERT_EQ(run(inf), inf.bytes.size());
    EXPECT_TRUE(viewport_rect(processor.regs()).empty());
}

TEST_F(GxFifo, CallsDisplayListsAndStopsRunawayRecursion) {
    constexpr uint32_t kInner = 0x80200000, kSelf = 0x80200100;
    Stream inner;
    inner.bp(bp::kGenMode, 0x42);
    mem.copy_in(kInner, inner.bytes);
    Stream self;
    self.u8(0x40).u32(kSelf).u32(9);  // calls itself
    mem.copy_in(kSelf, self.bytes);

    Stream s;
    s.u8(0x40).u32(kInner).u32(static_cast<uint32_t>(inner.bytes.size()));
    s.u8(0x40).u32(kSelf).u32(9);
    ASSERT_EQ(run(s), s.bytes.size());
    EXPECT_EQ(processor.regs().bp[bp::kGenMode], 0x42u);
    EXPECT_GT(processor.stats().display_lists, 2u);
    EXPECT_LT(processor.stats().display_lists, 20u);
}

TEST_F(GxFifo, LoadsIndexedXfFromArrays) {
    constexpr uint32_t kMatrices = 0x80300000;
    for (uint32_t i = 0; i < 24; ++i) mem.write32(kMatrices + 4 * i, 0x1000 + i);
    Stream s;
    s.cp(cp::kArrayBase + cp::kArrayXfA, kMatrices).cp(cp::kArrayStride + cp::kArrayXfA, 48);
    s.u8(0x20).u32(1u << 16 | 11u << 12 | 0x030);  // entry 1: 12 words to XF 0x30
    ASSERT_EQ(run(s), s.bytes.size());
    EXPECT_EQ(processor.regs().xf_mem[0x30], 0x100Cu);
    EXPECT_EQ(processor.regs().xf_mem[0x3B], 0x1017u);
    EXPECT_EQ(processor.stats().indexed_xf_loads, 1u);
}

TEST_F(GxFifo, LoadsTlutsAndForwardsCopiesAndInvalidations) {
    constexpr uint32_t kPalette = 0x80400000;
    for (uint32_t i = 0; i < 64; ++i) mem.write8(kPalette + i, static_cast<uint8_t>(i + 1));
    Stream s;
    s.bp(bp::kLoadTlut0, (kPalette & 0x1FFFFFFF) >> 5);
    s.bp(bp::kLoadTlut1, 3u | 2u << 10);  // TMEM offset 3 * 512, 2 * 32 bytes
    s.bp(bp::kCopyExecute, 0x4003);
    s.bp(bp::kTexInvalidate, 0);
    ASSERT_EQ(run(s), s.bytes.size());
    const std::vector<uint8_t>& tmem = processor.regs().tlut_mem;
    EXPECT_EQ(tmem[3 * 512], 1);
    EXPECT_EQ(tmem[3 * 512 + 63], 64);
    EXPECT_EQ(tmem[3 * 512 + 64], 0);
    ASSERT_EQ(backend.copies.size(), 1u);
    EXPECT_EQ(backend.copies[0], 0x4003u);
    EXPECT_EQ(backend.invalidations, 2);
}
