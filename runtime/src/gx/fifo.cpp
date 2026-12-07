#include "gx/fifo.h"

#include <algorithm>
#include <bit>
#include <cstring>

namespace redshell::gx {
namespace {

constexpr int kMaxDisplayListDepth = 8;

uint16_t be16(const uint8_t* p) { return static_cast<uint16_t>(p[0] << 8 | p[1]); }
uint32_t be32(const uint8_t* p) { return uint32_t{p[0]} << 24 | uint32_t{p[1]} << 16 | uint32_t{p[2]} << 8 | p[3]; }

enum AttrType : uint8_t { kNone = 0, kDirect = 1, kIndex8 = 2, kIndex16 = 3 };

constexpr uint32_t kComponentSize[8] = {1, 1, 2, 2, 4, 4, 4, 4};  // u8, s8, u16, s16, f32 (5-7 invalid)
constexpr uint32_t kColorSize[8] = {2, 3, 4, 2, 3, 4, 4, 4};      // 565, 888, 888x, 4444, 6666, 8888

struct Attr {
    uint8_t type = kNone;
    uint8_t format = 0;
    uint8_t count = 0;  // components
    float scale = 1.0f;

    uint32_t direct_size() const { return count * kComponentSize[format]; }
    uint32_t index_size() const { return type == kIndex8 ? 1 : 2; }
};

struct VertexFormat {
    bool position_matrix = false;
    bool tex_matrix[8] = {};
    Attr position, normal, color[2], tex[8];
    bool normal_index3 = false;
    uint32_t size = 0;
};

float fixed_scale(uint32_t format, uint32_t shift) {
    return format == 4 ? 1.0f : 1.0f / static_cast<float>(1u << std::min(shift, 31u));
}

VertexFormat vertex_format(const Registers& r, int vat) {
    VertexFormat f;
    const uint32_t lo = r.vcd_lo, hi = r.vcd_hi;
    const uint32_t a = r.vat_a[vat], b = r.vat_b[vat], c = r.vat_c[vat];
    f.position_matrix = bits(lo, 0, 1);
    for (int i = 0; i < 8; ++i) f.tex_matrix[i] = bits(lo, 1 + i, 1);

    f.position = {static_cast<uint8_t>(bits(lo, 9, 2)), static_cast<uint8_t>(bits(a, 1, 3)),
                  static_cast<uint8_t>(bits(a, 0, 1) ? 3 : 2), fixed_scale(bits(a, 1, 3), bits(a, 4, 5))};
    const uint32_t normal_format = bits(a, 10, 3);
    f.normal = {static_cast<uint8_t>(bits(lo, 11, 2)), static_cast<uint8_t>(normal_format),
                static_cast<uint8_t>(bits(a, 9, 1) ? 9 : 3),
                normal_format == 4 ? 1.0f : (normal_format <= 1 ? 1.0f / 64 : 1.0f / 16384)};
    f.normal_index3 = bits(a, 31, 1);
    for (int i = 0; i < 2; ++i) {
        f.color[i] = {static_cast<uint8_t>(bits(lo, 13 + 2 * i, 2)), static_cast<uint8_t>(bits(a, 14 + 4 * i, 3)),
                      static_cast<uint8_t>(bits(a, 13 + 4 * i, 1) ? 4 : 3), 1.0f};
    }
    // Texture coordinate formats are spread over VAT A, B and C.
    const uint32_t tex_count[8] = {bits(a, 21, 1), bits(b, 0, 1),  bits(b, 9, 1),  bits(b, 18, 1),
                                   bits(b, 27, 1), bits(c, 5, 1),  bits(c, 14, 1), bits(c, 23, 1)};
    const uint32_t tex_format[8] = {bits(a, 22, 3), bits(b, 1, 3),  bits(b, 10, 3), bits(b, 19, 3),
                                    bits(b, 28, 3), bits(c, 6, 3),  bits(c, 15, 3), bits(c, 24, 3)};
    const uint32_t tex_shift[8] = {bits(a, 25, 5), bits(b, 4, 5),  bits(b, 13, 5), bits(b, 22, 5),
                                   bits(c, 0, 5),  bits(c, 9, 5),  bits(c, 18, 5), bits(c, 27, 5)};
    for (int i = 0; i < 8; ++i) {
        f.tex[i] = {static_cast<uint8_t>(bits(hi, 2 * i, 2)), static_cast<uint8_t>(tex_format[i]),
                    static_cast<uint8_t>(tex_count[i] ? 2 : 1), fixed_scale(tex_format[i], tex_shift[i])};
    }

    uint32_t size = f.position_matrix;
    for (bool present : f.tex_matrix) size += present;
    auto add = [&size](const Attr& attr, uint32_t direct) {
        if (attr.type == kDirect) size += direct;
        if (attr.type >= kIndex8) size += attr.index_size();
    };
    add(f.position, f.position.direct_size());
    if (f.normal.type >= kIndex8 && f.normal.count == 9 && f.normal_index3) {
        size += 3 * f.normal.index_size();
    } else {
        add(f.normal, f.normal.direct_size());
    }
    for (const Attr& color : f.color) add(color, kColorSize[color.format]);
    for (const Attr& tex : f.tex) add(tex, tex.direct_size());
    f.size = size;
    return f;
}

float component(const uint8_t* p, uint32_t format) {
    switch (format) {
        case 0: return static_cast<float>(p[0]);
        case 1: return static_cast<float>(static_cast<int8_t>(p[0]));
        case 2: return static_cast<float>(be16(p));
        case 3: return static_cast<float>(static_cast<int16_t>(be16(p)));
        default: return std::bit_cast<float>(be32(p));
    }
}

void read_components(const uint8_t* p, const Attr& attr, uint32_t count, float* out) {
    const uint32_t step = kComponentSize[attr.format];
    for (uint32_t i = 0; i < count; ++i) out[i] = component(p + i * step, attr.format) * attr.scale;
}

uint8_t expand(uint32_t value, int width) {
    return static_cast<uint8_t>(width == 4 ? value * 17 : width == 5 ? (value << 3 | value >> 2) : (value << 2 | value >> 4));
}

void read_color(const uint8_t* p, uint32_t format, uint8_t out[4]) {
    switch (format) {
        case 0: {  // RGB565
            const uint32_t v = be16(p);
            out[0] = expand(bits(v, 11, 5), 5), out[1] = expand(bits(v, 5, 6), 6), out[2] = expand(bits(v, 0, 5), 5);
            out[3] = 255;
            break;
        }
        case 1:  // RGB888
        case 2:  // RGB888x
            out[0] = p[0], out[1] = p[1], out[2] = p[2], out[3] = 255;
            break;
        case 3: {  // RGBA4444
            const uint32_t v = be16(p);
            for (int i = 0; i < 4; ++i) out[i] = expand(bits(v, 12 - 4 * i, 4), 4);
            break;
        }
        case 4: {  // RGBA6666
            const uint32_t v = uint32_t{p[0]} << 16 | uint32_t{p[1]} << 8 | p[2];
            for (int i = 0; i < 4; ++i) out[i] = expand(bits(v, 18 - 6 * i, 6), 6);
            break;
        }
        default:  // RGBA8888
            std::memcpy(out, p, 4);
            break;
    }
}

}  // namespace

uint32_t CommandProcessor::vertex_size(int vat) const { return vertex_format(regs_, vat).size; }

size_t CommandProcessor::run(std::span<const uint8_t> bytes) {
    size_t offset = 0;
    while (offset < bytes.size()) {
        const size_t used = command(bytes.subspan(offset), 0);
        if (used == 0) break;
        offset += used;
        ++stats_.commands;
    }
    return offset;
}

void CommandProcessor::run_list(std::span<const uint8_t> bytes, int depth) {
    size_t offset = 0;
    while (offset < bytes.size()) {
        const size_t used = command(bytes.subspan(offset), depth);
        if (used == 0) break;  // a truncated command ends the list
        offset += used;
        ++stats_.commands;
    }
}

void CommandProcessor::call_display_list(uint32_t address, uint32_t size) { call_list(address, size, 1); }

void CommandProcessor::call_list(uint32_t address, uint32_t size, int depth) {
    ++stats_.display_lists;
    if (depth > kMaxDisplayListDepth || size == 0 || !Memory::is_mapped(address, size)) return;
    run_list({mem_.host(address), size}, depth);
}

size_t CommandProcessor::command(std::span<const uint8_t> bytes, int depth) {
    const uint8_t* p = bytes.data();
    const size_t available = bytes.size();
    const uint8_t opcode = p[0];
    auto unknown = [&] {
        // Real hardware would hang; skipping one byte keeps the stream going.
        ++stats_.unknown_opcodes;
        stats_.last_unknown_opcode = opcode;
        return size_t{1};
    };
    if (opcode >= 0xC0) return unknown();
    if (opcode & 0x80) {
        if (available < 3) return 0;
        const uint32_t count = be16(p + 1);
        const size_t size = 3 + size_t{count} * vertex_size(opcode & 7);
        if (available < size) return 0;
        draw(opcode, p + 3, count);
        return size;
    }
    switch (opcode) {
        case 0x00:  // NOP
        case 0x44:  // GPU metric marker
        case 0x48:  // invalidate vertex cache
            return 1;
        case 0x08:
            if (available < 6) return 0;
            load_cp(p[1], be32(p + 2));
            return 6;
        case 0x10: {
            if (available < 5) return 0;
            const uint32_t header = be32(p + 1);
            const uint32_t count = (header >> 16) + 1;
            const size_t size = 5 + 4 * size_t{count};
            if (available < size) return 0;
            load_xf(header & 0xFFFF, p + 5, count);
            return size;
        }
        case 0x20:
        case 0x28:
        case 0x30:
        case 0x38:
            if (available < 5) return 0;
            load_xf_indexed((opcode - 0x20) >> 3, be32(p + 1));
            return 5;
        case 0x40:
            if (available < 9) return 0;
            call_list(be32(p + 1), be32(p + 5), depth + 1);
            return 9;
        case 0x61:
            if (available < 5) return 0;
            load_bp(be32(p + 1));
            return 5;
        default:
            return unknown();
    }
}

void CommandProcessor::load_cp(uint8_t reg, uint32_t value) {
    ++stats_.cp_loads;
    switch (reg & 0xF0) {
        case cp::kMatIndexA: regs_.mat_index_a = value; break;
        case cp::kMatIndexB: regs_.mat_index_b = value; break;
        case cp::kVcdLo: regs_.vcd_lo = value; break;
        case cp::kVcdHi: regs_.vcd_hi = value; break;
        case cp::kVatA: regs_.vat_a[reg & 7] = value; break;
        case cp::kVatB: regs_.vat_b[reg & 7] = value; break;
        case cp::kVatC: regs_.vat_c[reg & 7] = value; break;
        case cp::kArrayBase: regs_.array_base[reg & 15] = value; break;
        case cp::kArrayStride: regs_.array_stride[reg & 15] = value & 0xFF; break;
        default: break;
    }
}

void CommandProcessor::load_xf(uint32_t address, const uint8_t* words, uint32_t count) {
    ++stats_.xf_loads;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t target = address + i;
        const uint32_t value = be32(words + 4 * i);
        if (target < xf::kMemSize) {
            regs_.xf_mem[target] = value;
        } else if (target >= xf::kRegBase && target < xf::kRegBase + xf::kRegCount) {
            regs_.xf[target - xf::kRegBase] = value;
        }
    }
}

// 0x20/0x28/0x30/0x38: load `count` words into XF from array 12-15 at `index`.
void CommandProcessor::load_xf_indexed(int array, uint32_t word) {
    ++stats_.indexed_xf_loads;
    const int slot = cp::kArrayXfA + array;
    const uint32_t index = word >> 16;
    const uint32_t count = bits(word, 12, 4) + 1;
    const uint32_t address = word & 0xFFF;
    const uint32_t source = regs_.array_base[slot] + index * regs_.array_stride[slot];
    if (!Memory::is_mapped(source, 4 * count)) return;
    uint8_t data[64];
    std::memcpy(data, mem_.host(source), 4 * count);
    load_xf(address, data, count);
    --stats_.xf_loads;
}

void CommandProcessor::load_bp(uint32_t word) {
    ++stats_.bp_loads;
    const uint8_t reg = static_cast<uint8_t>(word >> 24);
    const uint32_t value = word & 0xFFFFFF;
    if (reg == bp::kMask) {
        bp_mask_ = value;
        regs_.bp[reg] = value;
        return;
    }
    const uint32_t mask = bp_mask_;
    bp_mask_ = 0xFFFFFF;  // the mask applies to the next write only

    if (reg >= bp::kTevRegister0 && reg < bp::kTevRegister0 + 8) {
        // Bit 23 picks the bank (konst or color); a masked write merges with that bank's
        // own value, not with whatever the other bank last stored at this address.
        const bool konst = bits((regs_.bp[reg] & ~mask) | (value & mask), 23, 1);
        uint32_t& slot = (konst ? regs_.tev_konst : regs_.tev_color)[reg - bp::kTevRegister0];
        slot = (slot & ~mask) | (value & mask);
        regs_.bp[reg] = slot;
        return;
    }
    const uint32_t merged = (regs_.bp[reg] & ~mask) | (value & mask);
    regs_.bp[reg] = merged;
    switch (reg) {
        case bp::kCopyExecute:
            ++stats_.copies;
            if (backend_) backend_->copy(regs_, merged);
            break;
        case bp::kLoadTlut1: {
            // Source address in 32-byte units; destination and size in 512- and 32-byte units.
            ++stats_.tlut_loads;
            const uint32_t source = (regs_.bp[bp::kLoadTlut0] & 0xFFFFFF) << 5;
            const size_t offset = size_t{bits(merged, 0, 10)} * 512;
            const size_t size = std::min<size_t>(size_t{bits(merged, 10, 11)} * 32, regs_.tlut_mem.size() - offset);
            if (Memory::is_mapped(source, static_cast<uint32_t>(size))) {
                std::memcpy(regs_.tlut_mem.data() + offset, mem_.host(source), size);
            }
            if (backend_) backend_->invalidate_textures();
            break;
        }
        case bp::kTexInvalidate:
            if (backend_) backend_->invalidate_textures();
            break;
        default:
            break;
    }
}

void CommandProcessor::draw(uint8_t opcode, const uint8_t* data, uint32_t count) {
    const int vat = opcode & 7;
    const VertexFormat f = vertex_format(regs_, vat);
    ++stats_.draws;
    stats_.vertices += count;
    if (count == 0 || f.position.type == kNone) return;

    vertices_.resize(count);
    // Matrix indices that are not part of the vertex come from the CP registers.
    const uint8_t default_position = static_cast<uint8_t>(bits(regs_.mat_index_a, 0, 6));
    uint8_t default_tex[8];
    for (int i = 0; i < 8; ++i) {
        default_tex[i] = static_cast<uint8_t>(i < 4 ? bits(regs_.mat_index_a, 6 + 6 * i, 6)
                                                    : bits(regs_.mat_index_b, 6 * (i - 4), 6));
    }

    // Returns where an attribute's data is (the stream or guest memory) and advances.
    const uint8_t* cursor = data;
    auto locate = [&](const Attr& attr, int slot, uint32_t direct, uint32_t extra) -> const uint8_t* {
        if (attr.type == kDirect) {
            const uint8_t* at = cursor;
            cursor += direct;
            return at;
        }
        const uint32_t index = attr.type == kIndex8 ? *cursor : be16(cursor);
        cursor += attr.index_size();
        const uint32_t address = regs_.array_base[slot] + index * regs_.array_stride[slot] + extra;
        return Memory::is_mapped(address, direct) ? mem_.host(address) : nullptr;
    };

    for (uint32_t v = 0; v < count; ++v) {
        VertexInput& out = vertices_[v];
        std::memset(&out, 0, sizeof out);
        out.color[0][0] = out.color[0][1] = out.color[0][2] = out.color[0][3] = 255;
        out.color[1][0] = out.color[1][1] = out.color[1][2] = out.color[1][3] = 255;
        cursor = data + size_t{v} * f.size;

        // Matrix indices address 64 rows of XF memory; the top bits of the byte are ignored.
        out.position_matrix = f.position_matrix ? (*cursor++ & 0x3F) : default_position;
        for (int i = 0; i < 8; ++i) out.tex_matrix[i] = f.tex_matrix[i] ? (*cursor++ & 0x3F) : default_tex[i];

        if (const uint8_t* p = locate(f.position, cp::kArrayPosition, f.position.direct_size(), 0)) {
            read_components(p, f.position, f.position.count, out.position);
        }
        if (f.normal.type != kNone) {
            if (f.normal.type >= kIndex8 && f.normal.count == 9 && f.normal_index3) {
                // Three indices: normal, binormal and tangent each select their own entry.
                const uint32_t part = 3 * kComponentSize[f.normal.format];
                for (int k = 0; k < 3; ++k) {
                    if (const uint8_t* p = locate(f.normal, cp::kArrayNormal, part, k * part)) {
                        read_components(p, f.normal, 3, out.normal[k]);
                    }
                }
            } else if (const uint8_t* p = locate(f.normal, cp::kArrayNormal, f.normal.direct_size(), 0)) {
                read_components(p, f.normal, f.normal.count, &out.normal[0][0]);
            }
        }
        for (int i = 0; i < 2; ++i) {
            if (f.color[i].type == kNone) continue;
            if (const uint8_t* p = locate(f.color[i], cp::kArrayColor0 + i, kColorSize[f.color[i].format], 0)) {
                read_color(p, f.color[i].format, out.color[i]);
                if (f.color[i].count == 3) out.color[i][3] = 255;
            }
        }
        for (int i = 0; i < 8; ++i) {
            if (f.tex[i].type == kNone) continue;
            if (const uint8_t* p = locate(f.tex[i], cp::kArrayTex0 + i, f.tex[i].direct_size(), 0)) {
                read_components(p, f.tex[i], f.tex[i].count, out.tex[i]);
            }
        }
    }

    if (!backend_) return;
    DrawCall call;
    call.primitive = static_cast<Primitive>(bits(opcode, 3, 3));
    call.vat = vat;
    call.attributes.position_matrix = f.position_matrix;
    call.attributes.normal = f.normal.type != kNone;
    call.attributes.nbt = call.attributes.normal && f.normal.count == 9;
    for (int i = 0; i < 2; ++i) call.attributes.color[i] = f.color[i].type != kNone;
    for (int i = 0; i < 8; ++i) {
        call.attributes.tex[i] = f.tex[i].type != kNone;
        call.attributes.tex_matrix[i] = f.tex_matrix[i];
    }
    call.vertices = vertices_;
    backend_->draw(regs_, call);
}

}  // namespace redshell::gx
