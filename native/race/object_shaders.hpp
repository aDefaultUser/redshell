#pragma once

// Graphics pipeline of the course objects: per-vertex transform, lighting and
// texture coordinate generation, then the texture environment in integer
// arithmetic, both driven by the registers each material loads.
namespace native::object::shaders {

constexpr auto blocks = R"glsl(
layout(std140, binding=0) uniform Scene {
    vec4 projection;          // x and y scale, z scale and offset
    vec4 lightColor[8];
    vec4 lightPosition[8];    // eye space
    vec4 lightDirection[8];
    vec4 cosine[8];
    vec4 distance[8];
} scene;
layout(std140, binding=1) uniform Pose {
    vec4 position[384];       // three rows per matrix, eye space
    vec4 normal[384];
} pose;
layout(std140, binding=2) uniform Material {
    ivec4 counts;             // colors, texture coordinates, stages, indirect stages
    ivec4 control[2];         // color and alpha lighting controls per channel
    vec4 materialColor[2];
    vec4 ambientColor[2];
    ivec4 texgen[8];          // generator and post-transform registers, camera projection
    vec4 texMatrix[24];
    vec4 postMatrix[24];
    ivec4 compare;            // alpha compare register
    ivec4 stage[16];          // color, alpha, order, constant selection
    ivec4 stageIndirect[16];
    ivec4 swaps[4];
    ivec4 registers[4];
    ivec4 konst[4];
    ivec4 texinfo[8];         // width, height
    ivec4 indirect[4];        // map, coordinate, s and t shifts
    vec4 indirectMatrix[6];
    vec4 coordinateScale[8];
    vec4 fixedDepth;          // x: depth written instead of the fragment's, when not negative
} material;
)glsl";

constexpr auto vertex = R"glsl(
layout(location=0) in vec3 point;
layout(location=1) in vec3 normal;
layout(location=2) in vec4 color0;
layout(location=3) in vec4 color1;
layout(location=4) in vec2 uv[8];
layout(location=12) in int slot;

out vec4 channel[2];
out vec3 coordinate[8];

float row(int base, int r, vec4 v) {
    vec4 m = pose.position[base + r];
    precise float n = m.x*v.x + m.y*v.y + m.z*v.z + m.w*v.w;
    return n;
}

vec3 unit(vec3 v) {
    float n = sqrt(dot(v, v));
    return n > 0. ? v / n : v;
}

float lightFactor(int control, int l, vec3 eye, vec3 n) {
    int diffuse = (control >> 7) & 3;
    bool attenuate = ((control >> 9) & 1) != 0, spot = ((control >> 10) & 1) != 0;
    vec3 position = scene.lightPosition[l].xyz;
    vec3 c = scene.cosine[l].xyz, d = scene.distance[l].xyz;
    if (attenuate && !spot) {
        vec3 toLight = unit(position);
        float ndl = dot(n, toLight);
        float f = diffuse == 0 ? 1. : diffuse == 1 ? ndl : max(0., ndl);
        float a = ndl > 0. ? max(0., dot(n, unit(scene.lightDirection[l].xyz))) : 0.;
        float denominator = d.x + d.y*a + d.z*a*a;
        return f * max(0., c.x + c.y*a + c.z*a*a) / (denominator != 0. ? denominator : 1.);
    }
    vec3 offset = position - eye;
    float span = sqrt(dot(offset, offset));
    vec3 toLight = span > 0. ? offset / span : offset;
    float ndl = dot(n, toLight);
    float f = diffuse == 0 ? 1. : diffuse == 1 ? ndl : max(0., ndl);
    if (!attenuate) return f;
    float a = max(0., dot(toLight, scene.lightDirection[l].xyz));
    float denominator = d.x + d.y*span + d.z*span*span;
    return f * max(0., c.x + c.y*a + c.z*a*a) / (denominator != 0. ? denominator : 1.);
}

vec4 light(int index, vec4 vertexColor, vec3 eye, vec3 n) {
    vec4 result;
    for (int part = 0; part < 2; ++part) {
        int control = material.control[index][part];
        vec4 base = (control & 1) != 0 ? vertexColor : material.materialColor[index];
        vec4 lit = base;
        if ((control & 2) != 0) {
            vec4 sum = (control & 64) != 0 ? vertexColor : material.ambientColor[index];
            int mask = ((control >> 2) & 15) | (((control >> 11) & 15) << 4);
            for (int l = 0; l < 8; ++l)
                if ((mask & (1 << l)) != 0) sum += scene.lightColor[l] * lightFactor(control, l, eye, n);
            lit = base * clamp(sum, 0., 1.);
        }
        if (part == 0) result.rgb = lit.rgb; else result.a = lit.a;
    }
    return result;
}

void main() {
    int base = 3 * slot;
    vec4 p = vec4(point, 1.);
    precise vec3 eye = vec3(row(base, 0, p), row(base, 1, p), row(base, 2, p));
    precise vec2 xy = eye.xy * scene.projection.xy;
    precise float z = eye.z * scene.projection.z + scene.projection.w;
    precise vec4 clip;
    clip.xy = (xy*vec2(304,-228) - eye.z*vec2(304,228))*vec2(2./640., 2./528.) + eye.z;
    clip.z = (z*14092862. - eye.z*16777216.) / 16777216.;
    clip.w = -eye.z;
    gl_Position = clip;

    vec3 n = unit(vec3(dot(pose.normal[base].xyz, normal), dot(pose.normal[base+1].xyz, normal),
                       dot(pose.normal[base+2].xyz, normal)));
    channel[0] = material.counts.x > 0 ? light(0, color0, eye, n) : vec4(0.);
    channel[1] = material.counts.x > 1 ? light(1, color1, eye, n) : vec4(0.);

    for (int t = 0; t < 8; ++t) {
        coordinate[t] = vec3(0.);
        if (t >= material.counts.y) continue;
        int gen = material.texgen[t].x, post = material.texgen[t].y;
        int source = (gen >> 7) & 31, kind = (gen >> 4) & 7;
        vec4 src = vec4(0., 0., 1., 1.);
        if (source == 0) src.xyz = point;
        else if (source == 1) src.xyz = normal;
        else if (source >= 5 && source <= 12) src.xy = uv[source - 5];
        if (((gen >> 2) & 1) == 0) src.z = 1.;
        vec3 v;
        if (material.texgen[t].z != 0) {
            // Camera projection: screen position as homogeneous texture coordinates.
            v = vec3(.5*(scene.projection.x*eye.x - eye.z), .5*(-scene.projection.y*eye.y - eye.z), -eye.z);
            vec4 q = vec4(v, 1.);
            v = vec3(dot(material.postMatrix[3*t], q), dot(material.postMatrix[3*t+1], q),
                     dot(material.postMatrix[3*t+2], q));
        } else if (kind == 2 || kind == 3) {
            v = vec3(channel[kind - 2].xy, 1.);
        } else {
            vec4 r0 = material.texMatrix[3*t], r1 = material.texMatrix[3*t+1], r2 = material.texMatrix[3*t+2];
            v = vec3(dot(r0, src), dot(r1, src), ((gen >> 1) & 1) != 0 ? dot(r2, src) : 1.);
            if (((post >> 8) & 1) != 0) v = unit(v);
            vec4 q = vec4(v, 1.);
            v = vec3(dot(material.postMatrix[3*t], q), dot(material.postMatrix[3*t+1], q),
                     dot(material.postMatrix[3*t+2], q));
        }
        coordinate[t] = v;
    }
}
)glsl";

constexpr auto fragment = R"glsl(
layout(binding=0) uniform sampler2D maps[8];
in vec4 channel[2];
in vec3 coordinate[8];
out vec4 result;

ivec4 bytes(vec4 c) { return ivec4(round(clamp(c, 0., 1.) * 255.)); }

vec2 texels(int t) {
    vec3 c = coordinate[t];
    return c.xy / (c.z != 0. ? c.z : 1.) * material.coordinateScale[t].xy;
}

ivec4 fetch(int map, vec2 texel) {
    return bytes(texture(maps[map], texel / vec2(material.texinfo[map].xy)));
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
ivec3 kc;
int ka;

ivec3 colorInput(int sel) {
    if (sel < 8) return (sel & 1) != 0 ? ivec3(regs[sel >> 1].a) : regs[sel >> 1].rgb;
    if (sel == 8) return texel.rgb;
    if (sel == 9) return ivec3(texel.a);
    if (sel == 10) return raster.rgb;
    if (sel == 11) return ivec3(raster.a);
    if (sel == 12) return ivec3(255);
    if (sel == 13) return ivec3(128);
    if (sel == 14) return kc;
    return ivec3(0);
}
int alphaInput(int sel) {
    if (sel < 4) return regs[sel].a;
    if (sel == 4) return texel.a;
    if (sel == 5) return raster.a;
    if (sel == 6) return ka;
    return 0;
}

int pack(ivec3 v, int count) {
    int value = v.r;
    if (count > 1) value |= v.g << 8;
    if (count > 2) value |= v.b << 16;
    return value;
}

// (d + bias +/- lerp(a, b, c)) * scale with the hardware rounding, or a comparison.
ivec3 combine(ivec3 a, ivec3 b, ivec3 c, ivec3 d, int env, bool alpha) {
    a &= 255; b &= 255; c &= 255;
    int bias = (env >> 16) & 3, op = (env >> 18) & 1, scale = (env >> 20) & 3;
    ivec3 r;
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
        r = d + ivec3(pass.x ? c.x : 0, pass.y ? c.y : 0, pass.z ? c.z : 0);
    } else {
        int shift = scale == 1 ? 1 : scale == 2 ? 2 : 0;
        ivec3 cc = c + (c >> 7);
        ivec3 l = (((a * (256 - cc) + b * cc) << shift) + (op == 1 ? 127 : 128)) >> 8;
        ivec3 base = (d + (bias == 1 ? 128 : bias == 2 ? -128 : 0)) << shift;
        r = op == 1 ? base - l : base + l;
        if (scale == 3) r >>= 1;
    }
    return ((env >> 19) & 1) != 0 ? clamp(r, 0, 255) : clamp(r, -1024, 1023);
}

bool test(int value, int func, int ref) {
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

float wrapCoordinate(float x, int mode) {
    if (mode == 0) return x;
    if (mode >= 6) return 0.;
    float n = float(512 >> mode);
    return x - n * floor(x / n);
}

void main() {
    for (int i = 0; i < 4; ++i) regs[i] = material.registers[i];
    ivec3 indirectValue[4];
    for (int i = 0; i < 4; ++i) {
        indirectValue[i] = ivec3(0);
        if (i >= material.counts.w) continue;
        ivec4 is = material.indirect[i];
        ivec4 t = fetch(is.x, texels(is.y) / vec2(float(1 << is.z), float(1 << is.w)));
        indirectValue[i] = ivec3(t.a, t.b, t.g);
    }
    texel = ivec4(255);
    raster = ivec4(0);
    int colorDest = 0, alphaDest = 0;
    vec2 previous = vec2(0.);
    for (int s = 0; s < material.counts.z; ++s) {
        ivec4 st = material.stage[s];
        int colorEnv = st.x, alphaEnv = st.y, order = st.z;
        int cmd = material.stageIndirect[s].x;
        int format = (cmd >> 2) & 3;
        ivec3 ind = indirectValue[cmd & 3];
        int bump = 0, alphaSelect = (cmd >> 7) & 3;
        if (alphaSelect != 0) bump = (ind[alphaSelect - 1] << (format == 0 ? 0 : 6 - format)) & 0xf8;
        ind >>= format == 0 ? 0 : format + 2;
        int biasBits = (cmd >> 4) & 7, biasValue = format == 0 ? -128 : 1;
        for (int k = 0; k < 3; ++k)
            if (((biasBits >> k) & 1) != 0) ind[k] += biasValue;
        vec2 coord = texels((order >> 3) & 7);
        vec2 offset = vec2(0.);
        int m = (cmd >> 9) & 15;
        if (m >= 1 && m <= 3) {
            vec4 r0 = material.indirectMatrix[2*(m-1)], r1 = material.indirectMatrix[2*(m-1)+1];
            offset = vec2(dot(r0.xyz, vec3(ind)), dot(r1.xyz, vec3(ind))) * r0.w;
        } else if (m >= 5 && m <= 7) {
            offset = coord * (float(ind.x) / 256.) * material.indirectMatrix[2*(m-5)].w;
        } else if (m >= 9 && m <= 11) {
            offset = coord * (float(ind.y) / 256.) * material.indirectMatrix[2*(m-9)].w;
        }
        vec2 wrapped = vec2(wrapCoordinate(coord.x, (cmd >> 13) & 7), wrapCoordinate(coord.y, (cmd >> 16) & 7));
        vec2 final = wrapped + offset + (((cmd >> 20) & 1) != 0 ? previous : vec2(0.));
        previous = final;
        texel = ((order >> 6) & 1) != 0 ? swizzle(fetch(order & 7, final), (alphaEnv >> 2) & 3) : ivec4(255);
        int ch = (order >> 7) & 7;
        if (ch == 0) raster = swizzle(bytes(channel[0]), alphaEnv & 3);
        else if (ch == 1) raster = swizzle(bytes(channel[1]), alphaEnv & 3);
        else if (ch == 5) raster = ivec4(bump);
        else if (ch == 6) raster = ivec4(bump | (bump >> 5));
        else raster = ivec4(0);
        kc = konstColor(st.w & 31);
        ka = konstAlpha((st.w >> 5) & 31);
        ivec3 c = combine(colorInput((colorEnv >> 12) & 15), colorInput((colorEnv >> 8) & 15),
                          colorInput((colorEnv >> 4) & 15), colorInput(colorEnv & 15), colorEnv, false);
        int a = combine(ivec3(alphaInput((alphaEnv >> 13) & 7)), ivec3(alphaInput((alphaEnv >> 10) & 7)),
                        ivec3(alphaInput((alphaEnv >> 7) & 7)), ivec3(alphaInput((alphaEnv >> 4) & 7)),
                        alphaEnv, true).x;
        colorDest = (colorEnv >> 22) & 3;
        alphaDest = (alphaEnv >> 22) & 3;
        regs[colorDest].rgb = c;
        regs[alphaDest].a = a;
    }
    ivec4 value = clamp(ivec4(regs[colorDest].rgb, regs[alphaDest].a), 0, 255);
    int ac = material.compare.x;
    bool pass0 = test(value.a, (ac >> 16) & 7, ac & 255), pass1 = test(value.a, (ac >> 19) & 7, (ac >> 8) & 255);
    int logic = (ac >> 22) & 3;
    bool pass = logic == 0 ? pass0 && pass1 : logic == 1 ? pass0 || pass1 : logic == 2 ? pass0 != pass1
                                                                                         : pass0 == pass1;
    if (!pass) discard;
    gl_FragDepth = material.fixedDepth.x >= 0. ? material.fixedDepth.x : gl_FragCoord.z;
    result = vec4(value) / 255.;
}
)glsl";

}  // namespace native::object::shaders
