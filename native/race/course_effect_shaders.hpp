#pragma once

// Each pass reproduces one original draw or texture copy. Textures keep the
// scene's top-down row order, so a texture row is the frame buffer row of
// the original. Integer color math follows the original texture combiner.
namespace native::course::effect_shaders {

constexpr auto plane = R"glsl(#version 450 core
layout(location=0) uniform vec2 projection;
layout(location=1) uniform float distance;
void main() {
    vec2 corner = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2) * 2. - 1.;
    // The same depth arithmetic as the course geometry, at a fixed distance.
    precise float eye = -distance;
    precise float z = eye*projection.x + projection.y;
    precise float depth = (z*14092862. - eye*16777216.) / 16777216.;
    gl_Position = vec4(corner*distance, depth, distance);
}
)glsl";

#define NATIVE_EFFECT_COMMON                                     \
    "#version 450 core\n"                                        \
    "layout(binding=0) uniform sampler2D source;\n"              \
    "out vec4 color;\n"                                          \
    "ivec4 bytes(vec4 v) { return ivec4(round(clamp(v,0.,1.)*255.)); }\n" \
    "vec2 here() { return gl_FragCoord.xy / vec2(textureSize(source,0)); }\n"

// A half-size copy: the mean of each 2x2 block.
constexpr auto half = NATIVE_EFFECT_COMMON R"glsl(
vec4 load(ivec2 p) { return texelFetch(source, min(p, textureSize(source,0)-1), 0); }
void main() {
    ivec2 s = 2*ivec2(gl_FragCoord.xy);
    vec4 c = (load(s) + load(s+ivec2(1,0)) + load(s+ivec2(0,1)) + load(s+ivec2(1,1))) * 0.25;
    color = vec4(clamp(c.rgb,0.,1.), 1.);
}
)glsl";

// A full-size copy through the vertical filter 21, 22, 21 over 64, with
// lines beyond the copied area clamped to its edges.
constexpr auto filtered = NATIVE_EFFECT_COMMON R"glsl(
void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    int last = textureSize(source,0).y-1;
    vec4 c = texelFetch(source,p,0) * 22.;
    c = texelFetch(source,ivec2(p.x,max(p.y-1,0)),0) * 21. + c;
    c += texelFetch(source,ivec2(p.x,min(p.y+1,last)),0) * 21.;
    color = clamp(c / 64., 0., 1.);
}
)glsl";

// Half-size sampling with bilinear filtering at each 2x2 block's center.
constexpr auto reduce = NATIVE_EFFECT_COMMON R"glsl(
layout(location=0) uniform vec2 size;
void main() { color = vec4(bytes(texture(source, gl_FragCoord.xy / size)).rgb, 255) / 255.; }
)glsl";

// Twice the copy's luma minus the threshold. The pass multiplies the
// destination, which still holds the unfiltered half-size image.
constexpr auto bright = NATIVE_EFFECT_COMMON R"glsl(
layout(location=0) uniform ivec3 threshold;
void main() {
    vec4 c = texture(source, here());
    float y = clamp(dot(c.rgb, vec3(0.257, 0.504, 0.098)) + 16.0 / 255.0, 0.0, 1.0);
    int luma = bytes(vec4(y)).x;
    color = vec4(vec3(clamp(2*luma - 2*threshold, 0, 255)) / 255., 1.);
}
)glsl";

// Eight weighted taps summed in combiner stages: intermediate results keep
// 11 signed bits, the last stage optionally halves and clamps to a byte.
constexpr auto ring = NATIVE_EFFECT_COMMON R"glsl(
layout(location=0) uniform vec2 offsets[8];
layout(location=8) uniform int weight;
layout(location=9) uniform bool halve;
void main() {
    vec2 at = here();
    ivec3 sum = ivec3(0);
    for (int k = 0; k < 8; ++k) {
        ivec3 term = (bytes(texture(source, at + offsets[k])).rgb * weight + 128) >> 8;
        if (k < 7) sum = clamp(sum + term, -1024, 1023);
        else sum = clamp(halve ? (sum + term) >> 1 : sum + term, 0, 255);
    }
    color = vec4(vec3(sum) / 255., 1.);
}
)glsl";

// The two blurred levels, the coarse one stretched to the fine one's size.
constexpr auto merge = NATIVE_EFFECT_COMMON R"glsl(
layout(binding=1) uniform sampler2D coarse;
layout(location=0) uniform ivec2 weights;
void main() {
    vec2 at = here();
    ivec3 fine = clamp((bytes(texture(source, at)).rgb * weights.x + 128) >> 8, 0, 255);
    ivec3 sum = clamp(fine + ((bytes(texture(coarse, at)).rgb * weights.y + 128) >> 8), 0, 255);
    color = vec4(vec3(sum) / 255., 1.);
}
)glsl";

// Blur opacity at half size. One depth sample of each 2x2 block becomes
// perspective fog toward blue 63. The original reads that blue back as six
// alpha bits and uses them as an offset into the 64-entry opacity ramp.
constexpr auto opacity = NATIVE_EFFECT_COMMON R"glsl(
layout(binding=1) uniform sampler2D ramp;
layout(location=0) uniform vec4 fog;
void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    float stored = texelFetch(source, ivec2(2*p.x+1, 2*p.y), 0).r;
    int z = int(clamp(round(stored * 16777216.0), 0.0, 16777215.0));
    float depth = float(z) / 16777216.0;
    float denominator = fog.y - depth * fog.z;
    if (denominator == 0.0) denominator = 1.0 / 16777216.0;
    float v = clamp(fog.x / denominator - fog.w, 0.0, 1.0);
    int blue = (63 * int(round(v * 256.0))) >> 8;
    int alpha = blue << 2 | blue >> 4;
    float shift = dot(vec3(0., .5, 0.), vec3(alpha)) * .5;
    color = vec4(vec3(bytes(texture(ramp, vec2(shift, 0.) / vec2(64., 2.))).r) / 255., 1.);
}
)glsl";

// Four taps at half size. In the first mode the alpha adds the far opacity
// times the filtered ramp value.
constexpr auto cross = NATIVE_EFFECT_COMMON R"glsl(
layout(binding=1) uniform sampler2D opacity;
layout(location=0) uniform vec2 step;
layout(location=1) uniform ivec2 weights;
layout(location=2) uniform bool halve;
layout(location=3) uniform int far;
void main() {
    vec2 at = here();
    vec2 taps[4] = vec2[](vec2(step.x,0.), vec2(0.,step.y), vec2(-step.x,0.), vec2(0.,-step.y));
    ivec4 sum = ivec4(0);
    ivec4 weight = weights.xxxy;
    for (int k = 0; k < 4; ++k) {
        ivec4 term = (bytes(texture(source, at + taps[k])) * weight + 128) >> 8;
        if (k < 3) sum = clamp(sum + term, -1024, 1023);
        else sum = clamp(halve ? (sum + term) >> 1 : sum + term, 0, 255);
    }
    if (far > 0) sum.a = min(sum.a + ((bytes(texture(opacity, at)).r * far + 128) >> 8), 255);
    color = vec4(sum) / 255.;
}
)glsl";

// Stretch to the full frame for the blend. A negative alpha keeps the
// texture's alpha, otherwise the alpha is that constant.
constexpr auto stretch = NATIVE_EFFECT_COMMON R"glsl(
layout(location=2) uniform ivec3 tint;
layout(location=3) uniform int alpha;
void main() {
    ivec4 t = bytes(texture(source, gl_FragCoord.xy / vec2(608., 456.)));
    ivec3 c = clamp((t.rgb * tint + 128) >> 8, 0, 255);
    color = vec4(vec3(c), alpha < 0 ? t.a : alpha) / 255.;
}
)glsl";

#undef NATIVE_EFFECT_COMMON

}  // namespace native::course::effect_shaders
