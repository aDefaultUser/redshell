#pragma once

namespace native::race::racer_shaders {

// Vertex transform, lighting and texture generation of the race driver and vehicle
// materials. Matrices arrive in view space, one position and normal matrix per slot.
constexpr auto vertex = R"glsl(#version 450 core
layout(location=0) in vec3 point;
layout(location=1) in vec3 normal;
layout(location=2) in vec2 primary;
layout(location=3) in vec4 pigment;
layout(location=4) in uint slot;

struct Joint {
    vec4 position[3];
    vec4 normal[3];
};
layout(std430, binding=0) readonly buffer Joints { Joint joints[]; };

layout(std140, binding=1) uniform Frame {
    vec4 projection;  // x, y scale; z, w depth terms
    vec4 sun;         // view space position at a distance of 1e10
    vec4 sunlight;
    vec4 ambient;
} frame;

layout(std140, binding=2) uniform Material {
    ivec4 config;      // stages, alpha compare, flags, channel count
    ivec4 stage[16];
    ivec4 swaps[4];
    ivec4 regs[4];
    ivec4 konst[4];
    ivec4 control[2];  // color and alpha channel control
    vec4 tint[2];      // material color registers
    ivec4 generator[8];// x: 0 coordinates, 1 object normal, 2 view normal
    vec4 rows[16];     // two 2x3 rows per generator
} material;

layout(location=0) uniform int base;

out vec4 lit;
out vec2 uv[8];

float transform(vec3 v, vec4 m) {
    precise float n = v.x*m.x + v.y*m.y + v.z*m.z + m.w;
    return n;
}

vec3 unit(vec3 v) {
    precise float n = sqrt(v.x*v.x + v.y*v.y + v.z*v.z);
    return n > 0. ? v/n : v;
}

// One hardware light: diffuse function and the cosine and distance attenuation
// of a light with unit attenuation terms, as used by the race light set.
float factor(int control, vec3 eye, vec3 n) {
    int diffuse = (control >> 7) & 3;
    bool attenuate = ((control >> 9) & 1) != 0, spot = ((control >> 10) & 1) != 0;
    vec3 toLight = attenuate && !spot ? unit(frame.sun.xyz) : unit(frame.sun.xyz - eye);
    float d = dot(n, toLight);
    return diffuse == 0 ? 1. : diffuse == 1 ? d : max(0., d);
}

void channel(int control, vec4 vertexColor, vec4 tint, vec3 eye, vec3 n, int first, int count, inout vec4 color) {
    vec4 source = (control & 1) != 0 ? vertexColor : tint;
    vec4 result = source;
    if ((control & 2) != 0) {
        vec4 amb = (control & 64) != 0 ? vertexColor : frame.ambient;
        // The race light set enables only the sun, whatever the material mask.
        result = source * clamp(amb + frame.sunlight * factor(control, eye, n), 0., 1.);
    }
    for (int i = first; i < first + count; ++i) color[i] = result[i];
}

void main() {
    Joint j = joints[base + int(slot)];
    precise vec3 eye = vec3(transform(point, j.position[0]), transform(point, j.position[1]), transform(point, j.position[2]));
    vec3 viewNormal = unit(vec3(dot(normal, j.normal[0].xyz), dot(normal, j.normal[1].xyz), dot(normal, j.normal[2].xyz)));
    precise vec2 xy = eye.xy * frame.projection.xy;
    precise float z = eye.z*frame.projection.z + frame.projection.w;
    // The same viewport arithmetic as the course, so equal depths compare equal.
    precise vec4 clip;
    clip.xy = (xy*vec2(304,-228)-eye.z*vec2(304,228))*vec2(2./640.,2./528.) + eye.z;
    clip.z = (z*14092862. - eye.z*16777216.) / 16777216.;
    clip.w = -eye.z;
    gl_Position = clip;

    lit = vec4(1);
    channel(material.control[0].x, pigment, material.tint[0], eye, viewNormal, 0, 3, lit);
    channel(material.control[0].y, pigment, material.tint[0], eye, viewNormal, 3, 1, lit);

    for (int i = 0; i < 8; ++i) {
        int mode = material.generator[i].x;
        vec3 source = mode == 0 ? vec3(primary, 1.) : mode == 1 ? unit(normal) : viewNormal;
        vec4 s = material.rows[2*i], t = material.rows[2*i+1];
        precise vec2 pair = vec2(dot(source, s.xyz), dot(source, t.xyz));
        uv[i] = mode == 0 ? pair : pair + vec2(s.w, t.w);
    }
}
)glsl";

// The texture environment in integer units, after the reference GX shader.
constexpr auto fragment = R"glsl(#version 450 core
layout(location=0, index=0) out vec4 stored;
layout(location=0, index=1) out vec4 coverage;

layout(std140, binding=2) uniform Material {
    ivec4 config;
    ivec4 stage[16];
    ivec4 swaps[4];
    ivec4 regs[4];
    ivec4 konst[4];
    ivec4 control[2];
    vec4 tint[2];
    ivec4 generator[8];
    vec4 rows[16];
} material;

layout(binding=0) uniform sampler2D map0;
layout(binding=1) uniform sampler2D map1;
layout(binding=2) uniform sampler2D map2;
layout(binding=3) uniform sampler2D map3;
layout(binding=4) uniform sampler2D map4;
layout(binding=5) uniform sampler2D map5;
layout(binding=6) uniform sampler2D map6;
layout(binding=7) uniform sampler2D map7;

in vec4 lit;
in vec2 uv[8];

ivec4 bytes(vec4 c) { return ivec4(round(clamp(c, 0., 1.) * 255.)); }

vec2 coordinate(int index) {
    switch (index) {
        case 0: return uv[0];
        case 1: return uv[1];
        case 2: return uv[2];
        case 3: return uv[3];
        case 4: return uv[4];
        case 5: return uv[5];
        case 6: return uv[6];
        default: return uv[7];
    }
}

vec4 fetch(int map, vec2 p) {
    switch (map) {
        case 0: { vec2 n = textureSize(map0, 0); return texture(map0, (p*n)/n); }
        case 1: { vec2 n = textureSize(map1, 0); return texture(map1, (p*n)/n); }
        case 2: { vec2 n = textureSize(map2, 0); return texture(map2, (p*n)/n); }
        case 3: { vec2 n = textureSize(map3, 0); return texture(map3, (p*n)/n); }
        case 4: { vec2 n = textureSize(map4, 0); return texture(map4, (p*n)/n); }
        case 5: { vec2 n = textureSize(map5, 0); return texture(map5, (p*n)/n); }
        case 6: { vec2 n = textureSize(map6, 0); return texture(map6, (p*n)/n); }
        default: { vec2 n = textureSize(map7, 0); return texture(map7, (p*n)/n); }
    }
}

ivec4 swizzle(ivec4 c, int table) {
    ivec4 s = material.swaps[table];
    return ivec4(c[s.x], c[s.y], c[s.z], c[s.w]);
}

int fraction(int sel) { return sel == 0 ? 255 : 32 * (8 - sel); }

ivec3 konstColor(int sel) {
    if (sel < 8) return ivec3(fraction(sel));
    if (sel < 12) return ivec3(0);
    if (sel < 16) return material.konst[sel - 12].rgb;
    return ivec3(material.konst[(sel - 16) & 3][(sel - 16) >> 2]);
}

int konstAlpha(int sel) {
    if (sel < 8) return fraction(sel);
    if (sel < 16) return 0;
    return material.konst[(sel - 16) & 3][(sel - 16) >> 2];
}

ivec4 regs[4];
ivec4 texel, raster;
ivec3 constantColor;
int constantAlpha;

ivec3 colorInput(int sel) {
    switch (sel) {
        case 0: return regs[0].rgb;
        case 1: return ivec3(regs[0].a);
        case 2: return regs[1].rgb;
        case 3: return ivec3(regs[1].a);
        case 4: return regs[2].rgb;
        case 5: return ivec3(regs[2].a);
        case 6: return regs[3].rgb;
        case 7: return ivec3(regs[3].a);
        case 8: return texel.rgb;
        case 9: return ivec3(texel.a);
        case 10: return raster.rgb;
        case 11: return ivec3(raster.a);
        case 12: return ivec3(255);
        case 13: return ivec3(128);
        case 14: return constantColor;
        default: return ivec3(0);
    }
}

int alphaInput(int sel) {
    switch (sel) {
        case 0: return regs[0].a;
        case 1: return regs[1].a;
        case 2: return regs[2].a;
        case 3: return regs[3].a;
        case 4: return texel.a;
        case 5: return raster.a;
        case 6: return constantAlpha;
        default: return 0;
    }
}

int pack(ivec3 v, int count) {
    int value = v.r;
    if (count > 1) value |= v.g << 8;
    if (count > 2) value |= v.b << 16;
    return value;
}

// (d + bias +/- lerp(a, b, c)) * scale with the rounding of the hardware, or a comparison.
ivec3 combine(ivec3 a, ivec3 b, ivec3 c, ivec3 d, int env, bool alpha) {
    a &= 255; b &= 255; c &= 255;
    int bias = (env >> 16) & 3, op = (env >> 18) & 1, scale = (env >> 20) & 3;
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
            int pa = alpha ? a.x : pack(a, count), pb = alpha ? b.x : pack(b, count);
            pass = bvec3((mode & 1) == 0 ? pa > pb : pa == pb);
        }
        result = d + ivec3(pass.x ? c.x : 0, pass.y ? c.y : 0, pass.z ? c.z : 0);
    } else {
        int shift = scale == 1 ? 1 : scale == 2 ? 2 : 0;
        ivec3 cc = c + (c >> 7);
        ivec3 blend = (((a * (256 - cc) + b * cc) << shift) + (op == 1 ? 127 : 128)) >> 8;
        ivec3 offset = (d + (bias == 1 ? 128 : bias == 2 ? -128 : 0)) << shift;
        result = op == 1 ? offset - blend : offset + blend;
        if (scale == 3) result >>= 1;
    }
    return clamped ? clamp(result, 0, 255) : clamp(result, -1024, 1023);
}

bool compare(int value, int func, int reference) {
    switch (func) {
        case 0: return false;
        case 1: return value < reference;
        case 2: return value == reference;
        case 3: return value <= reference;
        case 4: return value > reference;
        case 5: return value != reference;
        case 6: return value >= reference;
        default: return true;
    }
}

void main() {
    for (int i = 0; i < 4; ++i) regs[i] = material.regs[i];
    ivec4 vertexColor = bytes(lit);
    int colorTarget = 0, alphaTarget = 0;
    for (int s = 0; s < material.config.x; ++s) {
        ivec4 st = material.stage[s];
        int colorEnv = st.x, alphaEnv = st.y, order = st.z;
        texel = ((order >> 6) & 1) != 0 ? swizzle(bytes(fetch(order & 7, coordinate((order >> 3) & 7))), (alphaEnv >> 2) & 3)
                                         : ivec4(255);
        int source = (order >> 7) & 7;
        raster = source == 0 ? swizzle(vertexColor, alphaEnv & 3) : ivec4(0);
        constantColor = konstColor(st.w & 31);
        constantAlpha = konstAlpha((st.w >> 5) & 31);
        ivec3 c = combine(colorInput((colorEnv >> 12) & 15), colorInput((colorEnv >> 8) & 15),
                          colorInput((colorEnv >> 4) & 15), colorInput(colorEnv & 15), colorEnv, false);
        int a = combine(ivec3(alphaInput((alphaEnv >> 13) & 7)), ivec3(alphaInput((alphaEnv >> 10) & 7)),
                        ivec3(alphaInput((alphaEnv >> 7) & 7)), ivec3(alphaInput((alphaEnv >> 4) & 7)),
                        alphaEnv, true).x;
        colorTarget = (colorEnv >> 22) & 3;
        alphaTarget = (alphaEnv >> 22) & 3;
        regs[colorTarget].rgb = c;
        regs[alphaTarget].a = a;
    }
    ivec4 result = clamp(ivec4(regs[colorTarget].rgb, regs[alphaTarget].a), 0, 255);
    int ac = material.config.y;
    bool pass0 = compare(result.a, (ac >> 16) & 7, ac & 255), pass1 = compare(result.a, (ac >> 19) & 7, (ac >> 8) & 255);
    int logic = (ac >> 22) & 3;
    bool pass = logic == 0 ? pass0 && pass1 : logic == 1 ? pass0 || pass1 : logic == 2 ? pass0 != pass1 : pass0 == pass1;
    if (!pass) discard;
    // Bit 8 of the flags selects the constant destination alpha in the low byte.
    int flags = material.config.z;
    int alpha = (flags & 256) != 0 ? flags & 255 : result.a;
    stored = vec4(vec3(result.rgb), float(alpha)) / 255.;
    coverage = vec4(0, 0, 0, float(result.a) / 255.);
}
)glsl";

// Darken every pixel by the alpha that the shadow volumes left behind.
constexpr auto screen = R"glsl(#version 450 core
void main() {
    vec2 corner = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(corner * 2. - 1., 0., 1.);
}
)glsl";

constexpr auto shade = R"glsl(#version 450 core
layout(location=0, index=0) out vec4 stored;
layout(location=0, index=1) out vec4 coverage;
void main() {
    stored = vec4(0, 0, 0, 1);
    coverage = vec4(0);
}
)glsl";

}  // namespace native::race::racer_shaders
