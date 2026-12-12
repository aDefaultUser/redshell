#include "gx/shaders.h"

#include <shaderc/shaderc.hpp>

namespace redshell::gx {

// Positions arrive in clip space (XF runs on the CPU). Interpolated frames move each
// vertex by the correction of its position matrix's motion slot, which takes (x, y, 1, w)
// (see interpolator.h).
const char* vertex_shader_source() {
    return R"(#version 450
layout(location = 0) in vec4 a_position;
layout(location = 1) in vec4 a_color0;
layout(location = 2) in vec4 a_color1;
layout(location = 3) in vec3 a_tex[8];
layout(location = 11) in uint a_slot;

layout(std140, set = 0, binding = 1) uniform Motion {
    ivec4 enabled;  // x: apply the corrections
    mat4 slots[10];
} motion;

layout(location = 0) out vec4 v_color0;
layout(location = 1) out vec4 v_color1;
layout(location = 2) out vec3 v_tex[8];

void main() {
    gl_Position = motion.enabled.x != 0 ? motion.slots[min(a_slot, 9u)] * vec4(a_position.xy, 1.0, a_position.w)
                                        : a_position;
    v_color0 = a_color0;
    v_color1 = a_color1;
    for (int i = 0; i < 8; ++i) v_tex[i] = a_tex[i];
}
)";
}

// The TEV in integer arithmetic: 8-bit inputs a, b, c, an 11-bit signed d, bias,
// scale, add/subtract, clamping and the comparison modes, with indirect texturing in
// front of every stage and the z texture, alpha test and fog behind the last one.
// Every value is in 0..255 units like the hardware. Variants: DUAL_SOURCE (the blend
// factors read the TEV alpha from a second output, so the stored alpha can differ),
// ZTEX (z textures rewrite the depth) and ALPHA_TEST (fragments failing the alpha
// compare are discarded).
const char* fragment_shader_source() {
    return R"(#version 450
layout(location = 0) in vec4 v_color0;
layout(location = 1) in vec4 v_color1;
layout(location = 2) in vec3 v_tex[8];
#ifdef DUAL_SOURCE
layout(location = 0, index = 0) out vec4 o_color;
layout(location = 0, index = 1) out vec4 o_blend;
#else
layout(location = 0) out vec4 o_color;
#endif

layout(std140, set = 0, binding = 0) uniform Draw {
    ivec4 config;        // stages, alpha compare, flags | constant alpha << 8, fog function
    ivec4 ztex;          // indirect stages, z texture op, z texture type, z texture bias
    ivec4 stage[16];     // color env, alpha env, order, konst select
    ivec4 stage_ind[16]; // indirect command
    ivec4 swaps[4];
    ivec4 regs[4];
    ivec4 konst[4];
    ivec4 texinfo[8];    // conversion mode, width, height
    ivec4 ind_stage[4];  // texture map, texture coordinate, s shift, t shift
    vec4 ind_matrix[6];  // matrix rows; row 0 w: 2^(scale - 17)
    vec4 tc_scale[8];    // texels per normalized unit (SU sizes)
    vec4 fog;            // a, b magnitude / 2^24, 2^-(b shift), c
    vec4 fog_color;      // rgb, w: orthographic
} u;

layout(set = 1, binding = 0) uniform sampler2D textures[8];

const int kFlagNoAlpha = 1;
const int kFlagConstantAlpha = 2;
const int kFlagBlending = 4;

vec3 texcoord(int index) {
    switch (index) {
        case 0: return v_tex[0];
        case 1: return v_tex[1];
        case 2: return v_tex[2];
        case 3: return v_tex[3];
        case 4: return v_tex[4];
        case 5: return v_tex[5];
        case 6: return v_tex[6];
        default: return v_tex[7];
    }
}

vec4 fetch(int map, vec2 uv) {
    switch (map) {
        case 0: return texture(textures[0], uv);
        case 1: return texture(textures[1], uv);
        case 2: return texture(textures[2], uv);
        case 3: return texture(textures[3], uv);
        case 4: return texture(textures[4], uv);
        case 5: return texture(textures[5], uv);
        case 6: return texture(textures[6], uv);
        default: return texture(textures[7], uv);
    }
}

// Reinterprets texels of EFB copies by their copy format (see ConvertMode).
vec4 convert(vec4 c, int mode) {
    float y = clamp(dot(c.rgb, vec3(0.257, 0.504, 0.098)) + 16.0 / 255.0, 0.0, 1.0);
    switch (mode) {
        case 1: return vec4(y);
        case 2: return vec4(vec3(y), c.a);
        case 3: return vec4(c.rgb, 1.0);
        case 4: return vec4(c.r);
        case 5: return vec4(vec3(c.r), c.a);
        case 6: return vec4(c.a);
        case 7: return vec4(c.g);
        case 8: return vec4(c.b);
        case 9: return vec4(vec3(c.r), c.g);
        case 10: return vec4(vec3(c.g), c.b);
        case 11: return vec4(vec3(c.g), c.r);
        case 12: return vec4(vec3(c.b), c.g);
        default: return c;
    }
}

ivec4 to_int(vec4 c) { return ivec4(round(clamp(c, 0.0, 1.0) * 255.0)); }

// A texture coordinate in texels: the perspective divide, then the SU scale.
vec2 texels(int tc) {
    vec3 t = texcoord(tc);
    return t.xy / (t.z != 0.0 ? t.z : 1.0) * u.tc_scale[tc].xy;
}

ivec4 sample_map(int map, vec2 coord) {
    return to_int(convert(fetch(map, coord / vec2(u.texinfo[map].yz)), u.texinfo[map].x));
}

ivec4 swizzle(ivec4 c, int table) {
    ivec4 s = u.swaps[table];
    return ivec4(c[s.x], c[s.y], c[s.z], c[s.w]);
}

int konst_fraction(int sel) { return sel == 0 ? 255 : 32 * (8 - sel); }  // 1, 7/8, ... 1/8

// Konst selections: 0-7 fractions, 12-15 K0-K3 rgb, 16-31 one channel of K0-K3 (r, g, b, a).
ivec3 konst_color(int sel) {
    if (sel < 8) return ivec3(konst_fraction(sel));
    if (sel < 12) return ivec3(0);
    if (sel < 16) return u.konst[sel - 12].rgb;
    return ivec3(u.konst[(sel - 16) & 3][(sel - 16) >> 2]);
}

int konst_alpha(int sel) {
    if (sel < 8) return konst_fraction(sel);
    if (sel < 16) return 0;
    return u.konst[(sel - 16) & 3][(sel - 16) >> 2];
}

ivec4 regs[4];
ivec4 tex_color;
ivec4 ras_color;
ivec3 konst_rgb;
int konst_a;

ivec3 color_input(int sel) {
    switch (sel) {
        case 0: return regs[0].rgb;
        case 1: return ivec3(regs[0].a);
        case 2: return regs[1].rgb;
        case 3: return ivec3(regs[1].a);
        case 4: return regs[2].rgb;
        case 5: return ivec3(regs[2].a);
        case 6: return regs[3].rgb;
        case 7: return ivec3(regs[3].a);
        case 8: return tex_color.rgb;
        case 9: return ivec3(tex_color.a);
        case 10: return ras_color.rgb;
        case 11: return ivec3(ras_color.a);
        case 12: return ivec3(255);
        case 13: return ivec3(128);
        case 14: return konst_rgb;
        default: return ivec3(0);
    }
}

int alpha_input(int sel) {
    switch (sel) {
        case 0: return regs[0].a;
        case 1: return regs[1].a;
        case 2: return regs[2].a;
        case 3: return regs[3].a;
        case 4: return tex_color.a;
        case 5: return ras_color.a;
        case 6: return konst_a;
        default: return 0;
    }
}

int pack_bits(ivec3 v, int count) {  // R8, GR16 or BGR24 as one integer
    int value = v.r;
    if (count > 1) value |= v.g << 8;
    if (count > 2) value |= v.b << 16;
    return value;
}

// One combiner channel set: (d + bias +/- lerp(a, b, c)) * scale, or a comparison.
// The scale is applied inside the lerp before its rounding (+128, or +127 when
// subtracting), so the low bits survive a multiply.
ivec3 combine(ivec3 a, ivec3 b, ivec3 c, ivec3 d, int env, bool alpha) {
    a &= 255; b &= 255; c &= 255;
    int bias = (env >> 16) & 3;
    int op = (env >> 18) & 1;
    int scale = (env >> 20) & 3;
    bool clamped = ((env >> 19) & 1) != 0;
    ivec3 result;
    if (bias == 3) {
        int mode = (scale << 1) | op;
        bvec3 pass;
        if (mode >= 6) {
            pass = mode == 6 ? greaterThan(a, b) : equal(a, b);
            if (alpha) pass = bvec3(mode == 6 ? a.x > b.x : a.x == b.x);
        } else {
            int count = mode / 2 + 1;
            int pa = alpha ? a.x : pack_bits(a, count);
            int pb = alpha ? b.x : pack_bits(b, count);
            bool p = (mode & 1) == 0 ? pa > pb : pa == pb;
            pass = bvec3(p);
        }
        result = d + ivec3(pass.x ? c.x : 0, pass.y ? c.y : 0, pass.z ? c.z : 0);
    } else {
        int shift = scale == 1 ? 1 : scale == 2 ? 2 : 0;
        ivec3 cc = c + (c >> 7);
        ivec3 lerp = (((a * (256 - cc) + b * cc) << shift) + (op == 1 ? 127 : 128)) >> 8;
        ivec3 base = (d + (bias == 1 ? 128 : bias == 2 ? -128 : 0)) << shift;
        result = op == 1 ? base - lerp : base + lerp;
        if (scale == 3) result >>= 1;
    }
    return clamped ? clamp(result, 0, 255) : clamp(result, -1024, 1023);
}

bool alpha_compare(int value, int func, int ref) {
    switch (func) {
        case 0: return false;
        case 1: return value < ref;
        case 2: return value == ref;
        case 3: return value <= ref;
        case 4: return value > ref;
        case 5: return value != ref;
        case 6: return value >= ref;
        default: return true;
    }
}

// Indirect wrapping of a regular coordinate: off, 256, 128, 64, 32 or 16 texels, or zero.
float wrap_coord(float x, int mode) {
    if (mode == 0) return x;
    if (mode >= 6) return 0.0;
    float n = float(512 >> mode);
    return x - n * floor(x / n);
}

void main() {
    for (int i = 0; i < 4; ++i) regs[i] = u.regs[i];

    // Indirect lookups: (s, t, u) are the texel's alpha, blue and green.
    ivec3 ind_values[4];
    for (int i = 0; i < 4; ++i) {
        ind_values[i] = ivec3(0);
        if (i >= u.ztex.x) continue;
        ivec4 is = u.ind_stage[i];
        ivec4 t = sample_map(is.x, texels(is.y) / vec2(float(1 << is.z), float(1 << is.w)));
        ind_values[i] = ivec3(t.a, t.b, t.g);
    }

    tex_color = ivec4(255);
    ivec4 raw_tex = ivec4(0);  // the last texel looked up, before the swap table
    ras_color = ivec4(0);
    int color_dest = 0, alpha_dest = 0;
    vec2 prev_coord = vec2(0.0);

    for (int s = 0; s < u.config.x; ++s) {
        ivec4 st = u.stage[s];
        int color_env = st.x, alpha_env = st.y, order = st.z;
        int ras_swap = alpha_env & 3, tex_swap = (alpha_env >> 2) & 3;

        // Indirect texturing: offset (and wrap) this stage's coordinate.
        int cmd = u.stage_ind[s].x;
        int format = (cmd >> 2) & 3;
        ivec3 ind = ind_values[cmd & 3];
        // Offsets come from the high bits of each byte, bump alpha from the low ones
        // (moved up to the top five); ITF_8 uses the whole byte for both.
        int bump_alpha = 0;
        int alpha_select = (cmd >> 7) & 3;
        if (alpha_select != 0) bump_alpha = (ind[alpha_select - 1] << (format == 0 ? 0 : 6 - format)) & 0xF8;
        ind >>= format == 0 ? 0 : format + 2;
        int bias_bits = (cmd >> 4) & 7;
        int bias_value = format == 0 ? -128 : 1;
        for (int k = 0; k < 3; ++k) {
            if (((bias_bits >> k) & 1) != 0) ind[k] += bias_value;
        }
        vec2 coord = texels((order >> 3) & 7);
        vec2 offset = vec2(0.0);
        int matrix = (cmd >> 9) & 15;
        if (matrix >= 1 && matrix <= 3) {
            vec4 r0 = u.ind_matrix[2 * (matrix - 1)], r1 = u.ind_matrix[2 * (matrix - 1) + 1];
            offset = vec2(dot(r0.xyz, vec3(ind)), dot(r1.xyz, vec3(ind))) * r0.w;
        } else if (matrix >= 5 && matrix <= 7) {  // dynamic: the coordinate scaled by s
            offset = coord * (float(ind.x) / 256.0) * u.ind_matrix[2 * (matrix - 5)].w;
        } else if (matrix >= 9 && matrix <= 11) {  // dynamic: the coordinate scaled by t
            offset = coord * (float(ind.y) / 256.0) * u.ind_matrix[2 * (matrix - 9)].w;
        }
        vec2 wrapped = vec2(wrap_coord(coord.x, (cmd >> 13) & 7), wrap_coord(coord.y, (cmd >> 16) & 7));
        vec2 final_coord = wrapped + offset + (((cmd >> 20) & 1) != 0 ? prev_coord : vec2(0.0));
        prev_coord = final_coord;

        if (((order >> 6) & 1) != 0) {
            raw_tex = sample_map(order & 7, final_coord);
            tex_color = swizzle(raw_tex, tex_swap);
        } else {
            tex_color = ivec4(255);
        }
        int channel = (order >> 7) & 7;
        if (channel == 0) ras_color = swizzle(to_int(v_color0), ras_swap);
        else if (channel == 1) ras_color = swizzle(to_int(v_color1), ras_swap);
        else if (channel == 5) ras_color = ivec4(bump_alpha);
        else if (channel == 6) ras_color = ivec4(bump_alpha | (bump_alpha >> 5));
        else ras_color = ivec4(0);

        konst_rgb = konst_color(st.w & 31);
        konst_a = konst_alpha((st.w >> 5) & 31);

        ivec3 c = combine(color_input((color_env >> 12) & 15), color_input((color_env >> 8) & 15),
                          color_input((color_env >> 4) & 15), color_input(color_env & 15), color_env, false);
        int a = combine(ivec3(alpha_input((alpha_env >> 13) & 7)), ivec3(alpha_input((alpha_env >> 10) & 7)),
                        ivec3(alpha_input((alpha_env >> 7) & 7)), ivec3(alpha_input((alpha_env >> 4) & 7)),
                        alpha_env, true).x;
        color_dest = (color_env >> 22) & 3;
        alpha_dest = (alpha_env >> 22) & 3;
        regs[color_dest].rgb = c;
        regs[alpha_dest].a = a;
    }

    ivec4 result = clamp(ivec4(regs[color_dest].rgb, regs[alpha_dest].a), 0, 255);

#ifdef ALPHA_TEST
    int ac = u.config.y;
    bool pass0 = alpha_compare(result.a, (ac >> 16) & 7, ac & 255);
    bool pass1 = alpha_compare(result.a, (ac >> 19) & 7, (ac >> 8) & 255);
    bool pass;
    switch ((ac >> 22) & 3) {
        case 0: pass = pass0 && pass1; break;
        case 1: pass = pass0 || pass1; break;
        case 2: pass = pass0 != pass1; break;
        default: pass = pass0 == pass1; break;
    }
    if (!pass) discard;
#endif

    // Depth in 24-bit units; a z texture (the last texel, unswapped) adds to or replaces it.
    float depth = gl_FragCoord.z;
#ifdef ZTEX
    int z = int(round(depth * 16777216.0));
    int ztype = u.ztex.z;
    int zt = ztype == 0 ? raw_tex.a : ztype == 1 ? raw_tex.r | raw_tex.a << 8
                                               : raw_tex.r << 16 | raw_tex.g << 8 | raw_tex.b;
    z = clamp((u.ztex.y == 1 ? z + zt : zt) + u.ztex.w, 0, 16777215);
    depth = float(z) / 16777216.0;
    gl_FragDepth = depth;
#endif

    int fog_fn = u.config.w;
    if (fog_fn >= 2) {
        // The hardware divides integers; a zero denominator becomes one 2^-24 step, so
        // the fog stays finite instead of 0 / 0 = NaN.
        float denom = u.fog.y - depth * u.fog.z;
        if (denom == 0.0) denom = 1.0 / 16777216.0;
        float ze = u.fog_color.w != 0.0 ? u.fog.x * depth : u.fog.x / denom;
        float v = clamp(ze - u.fog.w, 0.0, 1.0);
        float f;
        switch (fog_fn) {
            case 4: f = 1.0 - exp2(-8.0 * v); break;
            case 5: f = 1.0 - exp2(-8.0 * v * v); break;
            case 6: f = exp2(-8.0 * (1.0 - v)); break;
            case 7: f = exp2(-8.0 * (1.0 - v) * (1.0 - v)); break;
            default: f = v; break;
        }
        int weight = int(round(clamp(f, 0.0, 1.0) * 256.0));
        ivec3 fog_rgb = ivec3(round(u.fog_color.rgb * 255.0));
        result.rgb = (result.rgb * (256 - weight) + fog_rgb * weight) >> 8;
    }

    int flags = u.config.z;
    int stored_alpha = (flags & kFlagNoAlpha) != 0 ? 255 : (flags & kFlagConstantAlpha) != 0 ? (flags >> 8) & 255
                                                                                                : result.a;
#ifdef DUAL_SOURCE
    o_color = vec4(vec3(result.rgb), float(stored_alpha)) / 255.0;
    o_blend = vec4(0.0, 0.0, 0.0, float(result.a) / 255.0);
#else
    // Without a second output, blending needs the TEV alpha in the stored one.
    o_color = vec4(vec3(result.rgb), float((flags & kFlagBlending) != 0 ? result.a : stored_alpha)) / 255.0;
#endif
}
)";
}

// A triangle covering the target, for EFB copies.
const char* copy_vertex_shader_source() {
    return R"(#version 450
void main() {
    vec2 p = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";
}

// EFB copies: reads the color or depth buffer, applies the 2x2 box filter of
// half-size copies or the seven-tap vertical filter (with the line scaling of
// display copies), the display gamma, and encodes depth as (high, middle, low) bytes.
// Modes 3 and 4 instead reinterpret the EFB's 24 bits per pixel after a pixel format
// change, RGB8 -> RGBA6 and RGBA6 -> RGB8, pixel for pixel.
// Clears through a color write mask: the clear color is the copy push constants' filter0.
const char* fill_fragment_shader_source() {
    return R"(#version 450
layout(push_constant) uniform Fill {
    layout(offset = 32) ivec4 color;
} pc;
layout(location = 0) out vec4 o_color;

void main() { o_color = vec4(pc.color) / 255.0; }
)";
}

const char* copy_fragment_shader_source() {
    return R"(#version 450
#ifdef MSAA
layout(set = 0, binding = 0) uniform sampler2DMS efb_color;
layout(set = 0, binding = 1) uniform sampler2DMS efb_depth;
#else
layout(set = 0, binding = 0) uniform sampler2D efb_color;
layout(set = 0, binding = 1) uniform sampler2D efb_depth;
#endif
layout(push_constant) uniform Copy {
    ivec4 rect;     // source x, y, width, height
    ivec4 mode;     // x: 0 color, 1 depth, 2 color without alpha, 3/4 reinterpret;
                    // y: half; z: gamma; w: clamp
    ivec4 filter0;  // vertical filter coefficients 0-3 (sum 64)
    ivec4 filter1;  // coefficients 4-6, w: output lines
    ivec4 scale;    // x: target pixels per GX pixel (the internal resolution scale);
                    // y, z: EFB pixels per output pixel (0 as 1) and the offset of the
                    // one read (native resolution copies of a scaled EFB read its centers)
} pc;
layout(location = 0) out vec4 o_color;

// An EFB texel. A multisampled EFB is resolved as it is read: the mean color and the
// first sample's depth, or (rewriting it in place) the sample being shaded.
vec4 efb_texel(ivec2 at) {
#if defined(PER_SAMPLE)
    return texelFetch(efb_color, at, gl_SampleID);
#elif defined(MSAA)
    vec4 sum = vec4(0.0);
    int samples = textureSamples(efb_color);
    for (int i = 0; i < samples; ++i) sum += texelFetch(efb_color, at, i);
    return sum / float(samples);
#else
    return texelFetch(efb_color, at, 0);
#endif
}

float efb_depth_at(ivec2 at) {
#if defined(PER_SAMPLE)
    return texelFetch(efb_depth, at, gl_SampleID).r;
#else
    return texelFetch(efb_depth, at, 0).r;
#endif
}

ivec2 efb_size() {
#ifdef MSAA
    return textureSize(efb_color);
#else
    return textureSize(efb_color, 0);
#endif
}

vec4 load(int x, int y) {
    // Lines outside the source clamp to its edges when the clamp bits ask for it.
    if ((pc.mode.w & 1) != 0) y = max(y, pc.rect.y);
    if ((pc.mode.w & 2) != 0) y = min(y, pc.rect.y + pc.rect.w - 1);
    ivec2 at = clamp(ivec2(x, y), ivec2(0), efb_size() - 1);
    if (pc.mode.x == 1) return vec4(efb_depth_at(at));
    vec4 c = efb_texel(at);
    if (pc.mode.x == 2) c.a = 1.0;
    return c;
}

uint expand6(uint v) { return (v << 2) | (v >> 4); }

vec4 reinterpret(ivec2 at) {
    uvec4 v = uvec4(round(efb_texel(at) * 255.0));
    if (pc.mode.x == 3) {  // RGB8 bits read as RGBA6
        uint bits = v.r << 16 | v.g << 8 | v.b;
        uvec4 c6 = uvec4(bits >> 18, bits >> 12, bits >> 6, bits) & 63u;
        return vec4(expand6(c6.r), expand6(c6.g), expand6(c6.b), expand6(c6.a)) / 255.0;
    }
    uvec4 c6 = v >> 2u;  // RGBA6 bits read as RGB8
    uint bits = c6.r << 18 | c6.g << 12 | c6.b << 6 | c6.a;
    return vec4(float((bits >> 16) & 255u), float((bits >> 8) & 255u), float(bits & 255u), 255.0) / 255.0;
}

void main() {
    ivec2 o = ivec2(gl_FragCoord.xy);
    if (pc.mode.x >= 3) {
        o_color = reinterpret(o);
        return;
    }
    vec4 c;
    int step = max(pc.scale.y, 1);
    if (pc.mode.y != 0) {
        ivec2 s = pc.rect.xy + 2 * step * o + pc.scale.z;
        c = (load(s.x, s.y) + load(s.x + step, s.y) + load(s.x, s.y + step) + load(s.x + step, s.y + step)) * 0.25;
    } else {
        int x = pc.rect.x + o.x * step + pc.scale.z;
        int y = pc.rect.y + (o.y * step * pc.rect.w) / pc.filter1.w + pc.scale.z;
        if (pc.mode.x == 1) {
            c = load(x, y);
        } else {
            float above = float(pc.filter0.x + pc.filter0.y), here = float(pc.filter0.z + pc.filter0.w + pc.filter1.x);
            float below = float(pc.filter1.y + pc.filter1.z);
            // The taps are GX lines apart, so the filter keeps its reach at any scale. Taps
            // with no weight (the blur bypassed) are not loaded: with MSAA each load reads
            // every sample.
            int line = pc.scale.x;
            c = load(x, y) * here;
            if (above != 0.0) c = load(x, y - line) * above + c;
            if (below != 0.0) c += load(x, y + line) * below;
            c /= 64.0;
        }
    }
    if (pc.mode.x == 1) {
        uint z = uint(clamp(round(c.r * 16777216.0), 0.0, 16777215.0));
        o_color = vec4(float(z >> 16), float((z >> 8) & 255u), float(z & 255u), 255.0) / 255.0;
        return;
    }
    if (pc.mode.z != 0) c.rgb = pow(clamp(c.rgb, 0.0, 1.0), vec3(pc.mode.z == 1 ? 1.0 / 1.7 : 1.0 / 2.2));
    o_color = clamp(c, 0.0, 1.0);
}
)";
}

std::vector<uint32_t> compile_glsl(const std::string& source, ShaderStage stage, const char* name,
                                   std::string* error, std::initializer_list<const char*> defines) {
    shaderc::Compiler compiler;
    shaderc::CompileOptions options;
    for (const char* define : defines) options.AddMacroDefinition(define);
    options.SetOptimizationLevel(shaderc_optimization_level_performance);
    options.SetTargetEnvironment(shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_2);
    const auto kind = stage == ShaderStage::Vertex ? shaderc_vertex_shader : shaderc_fragment_shader;
    const shaderc::SpvCompilationResult result = compiler.CompileGlslToSpv(source, kind, name, options);
    if (result.GetCompilationStatus() != shaderc_compilation_status_success) {
        if (error) *error = std::string(name) + ": " + result.GetErrorMessage();
        return {};
    }
    return {result.cbegin(), result.cend()};
}

}  // namespace redshell::gx
