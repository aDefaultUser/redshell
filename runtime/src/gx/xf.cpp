#include "gx/xf.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace redshell::gx {
namespace {

struct Vec3 {
    float x = 0, y = 0, z = 0;
};

Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 normalize(Vec3 v) {
    const float length = std::sqrt(dot(v, v));
    return length > 0 ? Vec3{v.x / length, v.y / length, v.z / length} : v;
}

// Row `row` of the 3x4 (or 2x4) matrix at XF word address `base`, applied to (x, y, z, w).
float row_dot(const Registers& r, uint32_t base, int row, float x, float y, float z, float w) {
    const uint32_t a = base + 4 * row;
    return r.xf_float(a) * x + r.xf_float(a + 1) * y + r.xf_float(a + 2) * z + r.xf_float(a + 3) * w;
}

Vec3 normal_transform(const Registers& r, uint32_t base, const float n[3]) {
    auto row = [&](int i) {
        const uint32_t a = base + 3 * i;
        return r.xf_float(a) * n[0] + r.xf_float(a + 1) * n[1] + r.xf_float(a + 2) * n[2];
    };
    return {row(0), row(1), row(2)};
}

void unpack_color(uint32_t rgba, float out[4]) {
    for (int i = 0; i < 4; ++i) out[i] = static_cast<float>((rgba >> (24 - 8 * i)) & 0xFF) / 255.0f;
}

struct Light {
    float color[4];
    float cos_atten[3];
    float dist_atten[3];
    Vec3 position;
    Vec3 direction;
};

Light read_light(const Registers& r, int index) {
    const uint32_t base = xf::kLights + 16 * index;
    Light light;
    unpack_color(r.xf_mem[base + 3], light.color);
    for (int i = 0; i < 3; ++i) {
        light.cos_atten[i] = r.xf_float(base + 4 + i);
        light.dist_atten[i] = r.xf_float(base + 7 + i);
    }
    light.position = {r.xf_float(base + 10), r.xf_float(base + 11), r.xf_float(base + 12)};
    light.direction = {r.xf_float(base + 13), r.xf_float(base + 14), r.xf_float(base + 15)};
    return light;
}

// Diffuse * attenuation of one light at a vertex, for a channel control word.
float light_factor(uint32_t control, const Light& light, Vec3 position, Vec3 normal) {
    const uint32_t diffuse_fn = bits(control, 7, 2);
    const bool attenuate = bits(control, 9, 1);
    const bool spot = bits(control, 10, 1);
    if (attenuate && !spot) {
        // Specular: the light is at infinity in `position`; `direction` is the half vector.
        const Vec3 to_light = normalize(light.position);
        const float n_dot_l = dot(normal, to_light);
        float diffuse = diffuse_fn == 0 ? 1.0f : diffuse_fn == 1 ? n_dot_l : std::max(0.0f, n_dot_l);
        const float c = n_dot_l > 0 ? std::max(0.0f, dot(normal, normalize(light.direction))) : 0.0f;
        const float numerator = light.cos_atten[0] + light.cos_atten[1] * c + light.cos_atten[2] * c * c;
        const float denominator = light.dist_atten[0] + light.dist_atten[1] * c + light.dist_atten[2] * c * c;
        return diffuse * std::max(0.0f, numerator) / (denominator != 0 ? denominator : 1.0f);
    }
    const Vec3 offset = light.position - position;
    const float distance = std::sqrt(dot(offset, offset));
    const Vec3 to_light = distance > 0 ? Vec3{offset.x / distance, offset.y / distance, offset.z / distance} : offset;
    const float n_dot_l = dot(normal, to_light);
    const float diffuse = diffuse_fn == 0 ? 1.0f : diffuse_fn == 1 ? n_dot_l : std::max(0.0f, n_dot_l);
    if (!attenuate) return diffuse;
    const float c = std::max(0.0f, dot(to_light, light.direction));
    const float numerator = light.cos_atten[0] + light.cos_atten[1] * c + light.cos_atten[2] * c * c;
    const float denominator =
        light.dist_atten[0] + light.dist_atten[1] * distance + light.dist_atten[2] * distance * distance;
    return diffuse * std::max(0.0f, numerator) / (denominator != 0 ? denominator : 1.0f);
}

uint32_t light_mask(uint32_t control) { return bits(control, 2, 4) | bits(control, 11, 4) << 4; }

// One lighting channel component set: `first`..`first + count` of RGBA.
void light_channel(const Registers& r, uint32_t control, uint32_t material_reg, uint32_t ambient_reg,
                   const float vertex_color[4], const Light* lights, Vec3 position, Vec3 normal, int first,
                   int count, float out[4]) {
    float material[4], ambient[4];
    if (bits(control, 0, 1)) {
        std::memcpy(material, vertex_color, sizeof material);
    } else {
        unpack_color(r.xf[material_reg], material);
    }
    if (!bits(control, 1, 1)) {
        for (int i = first; i < first + count; ++i) out[i] = material[i];
        return;
    }
    if (bits(control, 6, 1)) {
        std::memcpy(ambient, vertex_color, sizeof ambient);
    } else {
        unpack_color(r.xf[ambient_reg], ambient);
    }
    float lit[4];
    std::memcpy(lit, ambient, sizeof lit);
    const uint32_t mask = light_mask(control);
    for (int l = 0; l < 8; ++l) {
        if (!(mask & (1u << l))) continue;
        const float factor = light_factor(control, lights[l], position, normal);
        for (int i = first; i < first + count; ++i) lit[i] += lights[l].color[i] * factor;
    }
    for (int i = first; i < first + count; ++i) out[i] = material[i] * std::clamp(lit[i], 0.0f, 1.0f);
}

}  // namespace

void transform_vertices(const Registers& r, const DrawCall& call, std::vector<OutputVertex>& out) {
    out.resize(call.vertices.size());

    const float p[6] = {r.xf_reg_float(xf::kProjection + 0), r.xf_reg_float(xf::kProjection + 1),
                        r.xf_reg_float(xf::kProjection + 2), r.xf_reg_float(xf::kProjection + 3),
                        r.xf_reg_float(xf::kProjection + 4), r.xf_reg_float(xf::kProjection + 5)};
    const bool orthographic = r.xf[xf::kProjection + 6] != 0;
    const float scale_x = r.xf_reg_float(xf::kViewport + 0), scale_y = r.xf_reg_float(xf::kViewport + 1);
    const float scale_z = r.xf_reg_float(xf::kViewport + 2), offset_x = r.xf_reg_float(xf::kViewport + 3);
    const float offset_y = r.xf_reg_float(xf::kViewport + 4), offset_z = r.xf_reg_float(xf::kViewport + 5);

    const uint32_t num_colors = std::min<uint32_t>(r.xf[xf::kNumColors] & 3, 2);
    const uint32_t num_texgens = std::min<uint32_t>(r.xf[xf::kNumTexGens] & 15, 8);
    const bool dual_tex = r.xf[xf::kDualTex] & 1;
    bool lighting = false;
    for (uint32_t c = 0; c < num_colors; ++c) {
        lighting |= bits(r.xf[xf::kColorControl0 + c], 1, 1) || bits(r.xf[xf::kAlphaControl0 + c], 1, 1);
    }
    for (uint32_t t = 0; t < num_texgens; ++t) lighting |= bits(r.xf[xf::kTexGen0 + t], 4, 3) == 1;  // emboss
    Light lights[8];
    if (lighting) {
        for (int l = 0; l < 8; ++l) lights[l] = read_light(r, l);
    }

    for (size_t v = 0; v < call.vertices.size(); ++v) {
        const VertexInput& in = call.vertices[v];
        OutputVertex& o = out[v];
        std::memset(&o, 0, sizeof o);
        o.matrix = in.position_matrix;

        const uint32_t pm = in.position_matrix * 4u;
        const Vec3 eye = {row_dot(r, pm, 0, in.position[0], in.position[1], in.position[2], 1),
                          row_dot(r, pm, 1, in.position[0], in.position[1], in.position[2], 1),
                          row_dot(r, pm, 2, in.position[0], in.position[1], in.position[2], 1)};
        const uint32_t nm = xf::kNormalMatrices + (in.position_matrix & 31) * 3u;
        const Vec3 normal = call.attributes.normal ? normalize(normal_transform(r, nm, in.normal[0])) : Vec3{};

        // GX clip space, then the viewport folded into Vulkan clip space for the EFB.
        float cx, cy, cz, cw;
        if (orthographic) {
            cx = p[0] * eye.x + p[1];
            cy = p[2] * eye.y + p[3];
            cw = 1.0f;
        } else {
            cx = p[0] * eye.x + p[1] * eye.z;
            cy = p[2] * eye.y + p[3] * eye.z;
            cw = -eye.z;
        }
        cz = p[4] * eye.z + p[5];
        o.position[0] = (cx * scale_x + (offset_x - 342.0f) * cw) * (2.0f / kEfbWidth) - cw;
        o.position[1] = (cy * scale_y + (offset_y - 342.0f) * cw) * (2.0f / kEfbHeight) - cw;
        o.position[2] = (cz * scale_z + offset_z * cw) * (1.0f / 16777216.0f);
        o.position[3] = cw;

        float vertex_color[2][4];
        for (int c = 0; c < 2; ++c) {
            for (int i = 0; i < 4; ++i) vertex_color[c][i] = in.color[c][i] / 255.0f;
        }
        for (uint32_t c = 0; c < num_colors; ++c) {
            light_channel(r, r.xf[xf::kColorControl0 + c], xf::kMaterial0 + c, xf::kAmbient0 + c, vertex_color[c],
                          lights, eye, normal, 0, 3, o.color[c]);
            light_channel(r, r.xf[xf::kAlphaControl0 + c], xf::kMaterial0 + c, xf::kAmbient0 + c, vertex_color[c],
                          lights, eye, normal, 3, 1, o.color[c]);
        }

        for (uint32_t t = 0; t < num_texgens; ++t) {
            const uint32_t gen = r.xf[xf::kTexGen0 + t];
            const bool stq = bits(gen, 1, 1);
            const bool abc1 = bits(gen, 2, 1);
            const uint32_t type = bits(gen, 4, 3);
            const uint32_t source = bits(gen, 7, 5);
            float src[4] = {0, 0, 1, 1};
            switch (source) {
                case 0: std::memcpy(src, in.position, 3 * sizeof(float)); break;
                case 1: std::memcpy(src, in.normal[0], 3 * sizeof(float)); break;
                case 3: std::memcpy(src, in.normal[1], 3 * sizeof(float)); break;
                case 4: std::memcpy(src, in.normal[2], 3 * sizeof(float)); break;
                default:
                    if (source >= 5 && source <= 12) {
                        src[0] = in.tex[source - 5][0];
                        src[1] = in.tex[source - 5][1];
                    }
                    break;
            }
            if (!abc1) src[2] = 1.0f;
            float s, tt, q;
            if (type == 2 || type == 3) {  // color: s, t from channel 0 / 1 red and green
                s = o.color[type - 2][0];
                tt = o.color[type - 2][1];
                q = 1.0f;
            } else if (type == 1) {
                // Emboss: an earlier coordinate shifted by the direction to a light,
                // projected onto the transformed second (s) and third (t) NBT vectors,
                // the XF's binormal T and B rows. They stay unnormalized: the normal
                // matrix's scale sets the strength of the effect.
                const uint32_t from = std::min<uint32_t>(bits(gen, 12, 3), 7);
                const Vec3 to_light = normalize(lights[bits(gen, 15, 3)].position - eye);
                const Vec3 binormal_t = normal_transform(r, nm, in.normal[1]);
                const Vec3 binormal_b = normal_transform(r, nm, in.normal[2]);
                s = o.tex[from][0] + dot(to_light, binormal_t);
                tt = o.tex[from][1] + dot(to_light, binormal_b);
                q = o.tex[from][2];
            } else {
                const uint32_t tm = in.tex_matrix[t] * 4u;
                s = row_dot(r, tm, 0, src[0], src[1], src[2], src[3]);
                tt = row_dot(r, tm, 1, src[0], src[1], src[2], src[3]);
                q = stq ? row_dot(r, tm, 2, src[0], src[1], src[2], src[3]) : 1.0f;
            }
            if (dual_tex && type == 0) {
                const uint32_t post = r.xf[xf::kPostTex0 + t];
                if (bits(post, 8, 1)) {
                    const Vec3 n = normalize({s, tt, q});
                    s = n.x, tt = n.y, q = n.z;
                }
                const uint32_t pt = xf::kPostMatrices + bits(post, 0, 6) * 4u;
                const float ps = row_dot(r, pt, 0, s, tt, q, 1);
                const float pt_ = row_dot(r, pt, 1, s, tt, q, 1);
                const float pq = row_dot(r, pt, 2, s, tt, q, 1);
                s = ps, tt = pt_, q = pq;
            }
            o.tex[t][0] = s;
            o.tex[t][1] = tt;
            o.tex[t][2] = q;
        }
    }
}

bool assemble_triangles(const Registers& r, Primitive primitive, std::span<const OutputVertex> v,
                        std::vector<OutputVertex>& out) {
    const size_t n = v.size();
    auto tri = [&](size_t a, size_t b, size_t c) {
        out.push_back(v[a]);
        out.push_back(v[b]);
        out.push_back(v[c]);
    };
    // A screen-aligned quad around a segment (or a point), `width` pixels wide.
    auto widen = [&](const OutputVertex& a, const OutputVertex& b, float width) {
        float dx = b.position[0] / b.position[3] - a.position[0] / a.position[3];
        float dy = b.position[1] / b.position[3] - a.position[1] / a.position[3];
        // Perpendicular in pixels, then back to clip units per vertex.
        float px = -dy * kEfbHeight, py = dx * kEfbWidth;
        const float length = std::sqrt(px * px + py * py);
        if (length <= 0) px = 0, py = 1;
        else px /= length, py /= length;
        const float ox = px * width / kEfbWidth, oy = py * width / kEfbHeight;  // half width in NDC
        OutputVertex q[4] = {a, a, b, b};
        const float sign[4] = {1, -1, 1, -1};
        for (int i = 0; i < 4; ++i) {
            q[i].position[0] += sign[i] * ox * q[i].position[3];
            q[i].position[1] += sign[i] * oy * q[i].position[3];
        }
        out.insert(out.end(), {q[0], q[1], q[2], q[1], q[3], q[2]});
    };
    const uint32_t size_reg = r.bp[bp::kLinePointSize];
    const float line_width = std::max(1.0f, static_cast<float>(bits(size_reg, 0, 8)) / 6.0f);
    const float point_size = std::max(1.0f, static_cast<float>(bits(size_reg, 8, 8)) / 6.0f);

    switch (primitive) {
        case Primitive::Quads:
        case Primitive::Quads2:
            for (size_t i = 0; i + 3 < n; i += 4) {
                tri(i, i + 1, i + 2);
                tri(i, i + 2, i + 3);
            }
            return true;
        case Primitive::Triangles:
            for (size_t i = 0; i + 2 < n; i += 3) tri(i, i + 1, i + 2);
            return true;
        case Primitive::TriangleStrip:
            for (size_t i = 2; i < n; ++i) {
                if (i % 2 == 0) tri(i - 2, i - 1, i);
                else tri(i - 1, i - 2, i);
            }
            return true;
        case Primitive::TriangleFan:
            for (size_t i = 2; i < n; ++i) tri(0, i - 1, i);
            return true;
        case Primitive::Lines:
            for (size_t i = 0; i + 1 < n; i += 2) widen(v[i], v[i + 1], line_width);
            return false;
        case Primitive::LineStrip:
            for (size_t i = 1; i < n; ++i) widen(v[i - 1], v[i], line_width);
            return false;
        case Primitive::Points:
            for (size_t i = 0; i < n; ++i) {
                OutputVertex a = v[i], b = v[i];
                // A horizontal segment of the point's size, widened vertically.
                a.position[0] -= point_size / kEfbWidth * a.position[3];
                b.position[0] += point_size / kEfbWidth * b.position[3];
                widen(a, b, point_size);
            }
            return false;
    }
    return true;
}

Rect viewport_rect(const Registers& r) {
    const float sx = std::fabs(r.xf_reg_float(xf::kViewport + 0)), sy = std::fabs(r.xf_reg_float(xf::kViewport + 1));
    const float ox = r.xf_reg_float(xf::kViewport + 3) - 342.0f, oy = r.xf_reg_float(xf::kViewport + 4) - 342.0f;
    // NaN or infinite registers would make the float-to-int conversion below undefined.
    if (!std::isfinite(sx) || !std::isfinite(sy) || !std::isfinite(ox) || !std::isfinite(oy)) return {0, 0, 0, 0};
    auto clamp = [](float value, uint32_t limit) {
        return static_cast<int>(std::clamp(std::floor(value + 0.5f), 0.0f, static_cast<float>(limit)));
    };
    return {clamp(ox - sx, kEfbWidth), clamp(oy - sy, kEfbHeight), clamp(ox + sx, kEfbWidth),
            clamp(oy + sy, kEfbHeight)};
}

Rect scissor_rect(const Registers& r) {
    // Corners are inclusive and biased by 342; the offset register holds (x / 2, y / 2) biased by 342.
    const uint32_t tl = r.bp[bp::kScissorTopLeft], br = r.bp[bp::kScissorBottomRight];
    const uint32_t offset = r.bp[bp::kScissorOffset];
    const int off_x = static_cast<int>(bits(offset, 0, 10)) * 2 - 342;
    const int off_y = static_cast<int>(bits(offset, 10, 10)) * 2 - 342;
    auto clamp = [](int value, uint32_t limit) { return std::clamp(value, 0, static_cast<int>(limit)); };
    return {clamp(static_cast<int>(bits(tl, 12, 11)) - 342 - off_x, kEfbWidth),
            clamp(static_cast<int>(bits(tl, 0, 11)) - 342 - off_y, kEfbHeight),
            clamp(static_cast<int>(bits(br, 12, 11)) - 342 - off_x + 1, kEfbWidth),
            clamp(static_cast<int>(bits(br, 0, 11)) - 342 - off_y + 1, kEfbHeight)};
}

}  // namespace redshell::gx
