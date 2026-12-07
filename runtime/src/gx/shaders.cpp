#include "gx/shaders.h"

#include <shaderc/shaderc.hpp>

namespace redshell::gx {

const char* vertex_shader_source() {
    return R"(#version 450
layout(location = 0) in vec4 a_position;
layout(location = 1) in vec4 a_color0;
layout(location = 2) in vec4 a_color1;
layout(location = 3) in vec3 a_tex[8];

layout(location = 0) out vec4 v_color0;
layout(location = 1) out vec4 v_color1;
layout(location = 2) out vec3 v_tex[8];

void main() {
    gl_Position = a_position;
    v_color0 = a_color0;
    v_color1 = a_color1;
    for (int i = 0; i < 8; ++i) v_tex[i] = a_tex[i];
}
)";
}

// The TEV in integer arithmetic: 8-bit inputs a, b, c, an 11-bit signed d, bias,
// scale, add/subtract, clamping and the comparison modes, followed by the alpha
// test and fog. Every value is in 0..255 units like the hardware.
const char* fragment_shader_source() {
    return R"(#version 450
layout(location = 0) in vec4 v_color0;
layout(location = 1) in vec4 v_color1;
layout(location = 2) in vec3 v_tex[8];
layout(location = 0) out vec4 o_color;

layout(std140, set = 0, binding = 0) uniform Draw {
    ivec4 config;     // stages, alpha compare, flags, fog function
    ivec4 stage[16];  // color env, alpha env, order, konst select
    ivec4 swaps[4];
    ivec4 regs[4];
    ivec4 konst[4];
    ivec4 texinfo[8]; // conversion mode, opaque
    vec4 fog;         // a, b magnitude, b shift scale, c
    vec4 fog_color;   // rgb, w: orthographic
} u;

layout(set = 1, binding = 0) uniform sampler2D textures[8];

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
        default: return c;
    }
}

ivec4 swizzle(ivec4 c, int table) {
    ivec4 s = u.swaps[table];
    return ivec4(c[s.x], c[s.y], c[s.z], c[s.w]);
}

ivec4 to_int(vec4 c) { return ivec4(round(clamp(c, 0.0, 1.0) * 255.0)); }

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

// One combiner channel set: returns d + lerp(a, b, c) with bias/scale/op, or a comparison.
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
        ivec3 cc = c + (c >> 7);
        ivec3 lerp = (a * (256 - cc) + b * cc + 128) >> 8;
        result = d + (op == 1 ? -lerp : lerp) + (bias == 1 ? 128 : bias == 2 ? -128 : 0);
        if (scale == 1) result *= 2;
        else if (scale == 2) result *= 4;
        else if (scale == 3) result >>= 1;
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

void main() {
    for (int i = 0; i < 4; ++i) regs[i] = u.regs[i];
    tex_color = ivec4(0);
    ras_color = ivec4(0);
    int color_dest = 0, alpha_dest = 0;

    for (int s = 0; s < u.config.x; ++s) {
        ivec4 st = u.stage[s];
        int color_env = st.x, alpha_env = st.y, order = st.z;
        int ras_swap = alpha_env & 3, tex_swap = (alpha_env >> 2) & 3;

        if (((order >> 6) & 1) != 0) {
            int map = order & 7;
            vec3 tc = texcoord((order >> 3) & 7);
            vec2 uv = tc.xy / (tc.z != 0.0 ? tc.z : 1.0);
            vec4 texel = fetch(map, uv);
            if (u.texinfo[map].y != 0) texel.a = 1.0;  // copied from an EFB without alpha
            tex_color = swizzle(to_int(convert(texel, u.texinfo[map].x)), tex_swap);
        } else {
            tex_color = ivec4(255);
        }
        int channel = (order >> 7) & 7;
        if (channel == 0) ras_color = swizzle(to_int(v_color0), ras_swap);
        else if (channel == 1) ras_color = swizzle(to_int(v_color1), ras_swap);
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

    vec4 color = vec4(result) / 255.0;
    int fog_fn = u.config.w;
    if (fog_fn >= 2) {
        float z = gl_FragCoord.z;
        float ze = u.fog_color.w != 0.0 ? u.fog.x * z : u.fog.x / (u.fog.y - z * u.fog.z);
        float v = max(ze - u.fog.w, 0.0);
        float f;
        switch (fog_fn) {
            case 4: f = 1.0 - exp2(-8.0 * v); break;
            case 5: f = 1.0 - exp2(-8.0 * v * v); break;
            case 6: f = exp2(-8.0 * (1.0 - v)); break;
            case 7: f = exp2(-8.0 * (1.0 - v) * (1.0 - v)); break;
            default: f = v; break;
        }
        color.rgb = mix(color.rgb, u.fog_color.rgb, clamp(f, 0.0, 1.0));
    }
    o_color = color;
}
)";
}

std::vector<uint32_t> compile_glsl(const std::string& source, ShaderStage stage, const char* name,
                                   std::string* error) {
    shaderc::Compiler compiler;
    shaderc::CompileOptions options;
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
