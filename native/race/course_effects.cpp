#include "course_effects.hpp"

#include "course_camera.hpp"
#include "course_effect_shaders.hpp"
#include "course_shaders.hpp"

#define GL_GLEXT_PROTOTYPES
#include <GL/glcorearb.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace native::course {
namespace {
constexpr int width = 608, height = 456;

struct Reader {
    const Bytes& bytes;
    std::uint32_t word(std::size_t at) const {
        return std::uint32_t(bytes[at]) << 24 | std::uint32_t(bytes[at + 1]) << 16 |
               std::uint32_t(bytes[at + 2]) << 8 | bytes[at + 3];
    }
    float number(std::size_t at) const { return std::bit_cast<float>(word(at)); }
};

// The combiner interpolates with c + (c >> 7), so that 255 passes a value unchanged.
int lerpWeight(int constant) { return constant + (constant >> 7); }

// A blur's tap weight. The original doubles a constant below one half and
// halves the sum in its last combiner stage instead.
struct TapWeight {
    int weight;
    bool halve;
};
TapWeight tapWeight(int constant) {
    constant = std::clamp(constant, 0, 255);
    const bool halve = constant < 128;
    return {lerpWeight(halve ? 2 * constant : constant), halve};
}
int byteScale(float fraction) { return int(255.f * std::clamp(fraction, 0.f, 1.f)); }

struct Glow {
    std::array<int, 3> threshold{}, tint{};
    float radius{}, ringRadius{};
    TapWeight first{};
    std::vector<TapWeight> rings;
    std::array<int, 2> merge{};
};

// PBLM version 1. Every course file uses blend index 1, the screen blend
// applied below; other indices and ring counts leave the glow off.
std::optional<Glow> readGlow(const Archive& members) {
    const auto found = members.find("posteffect/posteffect.bblm");
    if (found == members.end()) return {};
    const Reader file{found->second};
    if (file.bytes.size() < 0xa4 || file.word(0) != 0x50424c4d || file.bytes[0x80] != 1) return {};
    const unsigned rings = file.bytes[0x81];
    if (rings < 1 || rings > 2) return {};
    for (std::size_t at : {0x10, 0x20, 0x24, 0x40, 0x44, 0x64, 0x9c, 0xa0})
        if (!std::isfinite(file.number(at))) return {};
    Glow glow;
    const float scale = (16.f + 219.f * file.number(0x10)) / 255.f;
    for (int c = 0; c < 3; ++c) {
        glow.threshold[c] = std::clamp(int(float(file.bytes[0x14 + c]) * scale), 0, 255);
        glow.tint[c] = lerpWeight(file.bytes[0x18 + c]);
    }
    glow.radius = file.number(0x20);
    glow.first = tapWeight(byteScale(file.number(0x24)));
    // Every ring uses the same radius. Ring i has 8 (i + 1) taps.
    glow.ringRadius = file.number(0x40);
    for (unsigned i = 0; i < rings; ++i) glow.rings.push_back(tapWeight(byteScale(file.number(0x44 + 0x20 * i))));
    glow.merge = {lerpWeight(byteScale(file.number(0x9c))), lerpWeight(byteScale(file.number(0xa0)))};
    return glow;
}

struct Blur {
    // A plane at the far distance blends the blur over farther pixels.
    // Otherwise perspective fog through an opacity ramp chooses the blend.
    bool plane = true;
    float center = 20000, range = 1, radius = 1;
    int far = 100;
    bool quartic = false;
};

// PDOF. A course without a readable file still gets the default plane.
// Mode 0 is a different path that no course file selects, so it stays off,
// like unknown modes. Every file has near opacity 0 and four taps, the only
// combination handled here.
std::optional<Blur> readBlur(const Archive& members) {
    const auto found = members.find("posteffect/posteffect.bdof");
    if (found == members.end()) return Blur{};
    const Reader file{found->second};
    if (file.bytes.size() < 0x50 || file.word(0) != 0x50444f46) return Blur{};
    const unsigned mode = file.bytes[0x14];
    if (mode != 1 && mode != 2) return {};
    Blur blur;
    blur.plane = mode == 2;
    blur.far = file.bytes[0x13];
    // The curve byte indexes a three-entry table. Some plane files hold 0x1F,
    // which the ramp never reads.
    blur.quartic = file.bytes[0x16] == 2;
    blur.center = file.number(0x18);
    blur.range = file.number(0x1c);
    blur.radius = file.number(0x24);
    if (!std::isfinite(blur.center) || !std::isfinite(blur.range) || !std::isfinite(blur.radius)) return {};
    return blur;
}

// GXSetFog's perspective registers, as the shader reads them back.
std::array<float, 4> fogRegisters(float start, float end, float near, float far) {
    float a = 0, b = .5f, c = 0;
    if (far != near && end != start) {
        a = far * near / ((far - near) * (end - start));
        b = far / (far - near);
        c = start / (end - start);
    }
    if (!std::isfinite(a) || !std::isfinite(b) || !std::isfinite(c)) a = 0, b = .5f, c = 0;
    int exponent = 0;
    while (b > 1.0) {
        b /= 2;
        ++exponent;
    }
    while (b > 0 && b < 0.5) {
        b *= 2;
        --exponent;
    }
    // The register floats keep eleven mantissa bits.
    auto truncated = [](float v) { return std::bit_cast<float>(std::bit_cast<std::uint32_t>(v) & 0xfffff000u); };
    const auto magnitude = std::uint32_t(8388638.f * b);
    return {truncated(a / std::ldexp(1.f, exponent + 1)), float(magnitude) / 16777216.f,
            std::ldexp(1.f, -(exponent + 1)), truncated(c)};
}

void require(bool condition, const char* reason) {
    if (!condition) throw std::runtime_error(std::string("Course effects: ") + reason);
}

GLuint link(const char* vertex, const char* fragment) {
    const GLuint program = glCreateProgram();
    for (const auto& [type, text] : {std::pair{GL_VERTEX_SHADER, vertex}, std::pair{GL_FRAGMENT_SHADER, fragment}}) {
        const GLuint shader = glCreateShader(type);
        glShaderSource(shader, 1, &text, nullptr);
        glCompileShader(shader);
        GLint compiled{};
        glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
        if (!compiled) {
            char log[4096]{};
            glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
            glDeleteShader(shader);
            glDeleteProgram(program);
            throw std::runtime_error(std::string("Course effect shader failed: ") + log);
        }
        glAttachShader(program, shader);
        glDeleteShader(shader);
    }
    glLinkProgram(program);
    GLint linked{};
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[4096]{};
        glGetProgramInfoLog(program, sizeof(log), nullptr, log);
        glDeleteProgram(program);
        throw std::runtime_error(std::string("Course effect program failed: ") + log);
    }
    return program;
}

struct Target {
    GLuint texture{}, frame{};
    int width{}, height{};

    void create(int w, int h) {
        width = w;
        height = h;
        glCreateTextures(GL_TEXTURE_2D, 1, &texture);
        glTextureStorage2D(texture, 1, GL_RGBA8, w, h);
        glCreateFramebuffers(1, &frame);
        glNamedFramebufferTexture(frame, GL_COLOR_ATTACHMENT0, texture, 0);
        require(glCheckNamedFramebufferStatus(frame, GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
                "invalid target");
    }
    void destroy() {
        glDeleteFramebuffers(1, &frame);
        glDeleteTextures(1, &texture);
    }
};

GLint integer(GLenum name) {
    GLint value{};
    glGetIntegerv(name, &value);
    return value;
}

// The state the passes change, restored afterwards.
struct State {
    GLint program = integer(GL_CURRENT_PROGRAM), vertices = integer(GL_VERTEX_ARRAY_BINDING);
    GLint frame = integer(GL_DRAW_FRAMEBUFFER_BINDING), active = integer(GL_ACTIVE_TEXTURE);
    GLint depthFunc = integer(GL_DEPTH_FUNC), depthMask = integer(GL_DEPTH_WRITEMASK);
    GLboolean depthTest = glIsEnabled(GL_DEPTH_TEST), cull = glIsEnabled(GL_CULL_FACE);
    GLboolean blend = glIsEnabledi(GL_BLEND, 0), scissor = glIsEnabledi(GL_SCISSOR_TEST, 0);
    GLboolean mask[4]{};
    GLint factors[4]{}, equations[2]{}, textures[2]{}, samplers[2]{};
    GLfloat viewport[4]{};

    State() {
        glGetBooleani_v(GL_COLOR_WRITEMASK, 0, mask);
        glGetFloati_v(GL_VIEWPORT, 0, viewport);
        const GLenum keys[] = {GL_BLEND_SRC_RGB, GL_BLEND_DST_RGB, GL_BLEND_SRC_ALPHA, GL_BLEND_DST_ALPHA};
        for (int i = 0; i < 4; ++i) glGetIntegeri_v(keys[i], 0, &factors[i]);
        glGetIntegeri_v(GL_BLEND_EQUATION_RGB, 0, &equations[0]);
        glGetIntegeri_v(GL_BLEND_EQUATION_ALPHA, 0, &equations[1]);
        for (int i = 0; i < 2; ++i) {
            glGetIntegeri_v(GL_TEXTURE_BINDING_2D, i, &textures[i]);
            glGetIntegeri_v(GL_SAMPLER_BINDING, i, &samplers[i]);
        }
    }
    ~State() {
        glUseProgram(program);
        glBindVertexArray(vertices);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, frame);
        for (int i = 0; i < 2; ++i) {
            glBindTextureUnit(i, textures[i]);
            glBindSampler(i, samplers[i]);
        }
        glActiveTexture(active);
        glDepthFunc(depthFunc);
        glDepthMask(depthMask);
        auto toggle = [](GLenum cap, bool on) { on ? glEnable(cap) : glDisable(cap); };
        toggle(GL_DEPTH_TEST, depthTest);
        toggle(GL_CULL_FACE, cull);
        blend ? glEnablei(GL_BLEND, 0) : glDisablei(GL_BLEND, 0);
        scissor ? glEnablei(GL_SCISSOR_TEST, 0) : glDisablei(GL_SCISSOR_TEST, 0);
        glBlendFuncSeparatei(0, factors[0], factors[1], factors[2], factors[3]);
        glBlendEquationSeparatei(0, equations[0], equations[1]);
        glColorMaski(0, mask[0], mask[1], mask[2], mask[3]);
        glViewportIndexedfv(0, viewport);
    }
};

// Tap offsets around a circle in texture coordinates, starting on positive
// x. A ring of more than eight taps is drawn eight at a time.
std::array<float, 16> circle(float radius, int taps, int first, const Target& source) {
    std::array<float, 16> offsets{};
    for (int k = 0; k < 8; ++k) {
        const float angle = 2.f * std::numbers::pi_v<float> * float(first + k) / float(taps);
        offsets[2 * k] = radius * std::cos(angle) / float(source.width);
        offsets[2 * k + 1] = radius * std::sin(angle) / float(source.height);
    }
    return offsets;
}

void blendWith(GLenum source, GLenum destination) {
    glEnablei(GL_BLEND, 0);
    glBlendEquationi(0, GL_FUNC_ADD);
    glBlendFunci(0, source, destination);
}
}  // namespace

struct CourseEffects::Impl {
    std::optional<Glow> glow;
    std::optional<Blur> blur;
    GLuint vertices{}, linear{}, ramp{};
    GLuint half{}, filtered{}, reduce{}, bright{}, ring{}, merge{}, opacity{}, cross{}, stretch{}, plane{};
    Target image, depth[3], levels[3], low[2];

    Impl(const Archive& members, bool withGlow)
        : glow(withGlow ? readGlow(members) : std::nullopt), blur(readBlur(members)) {}
    ~Impl() {
        for (GLuint program : {half, filtered, reduce, bright, ring, merge, opacity, cross, stretch, plane})
            glDeleteProgram(program);
        for (auto* target : {&image, &depth[0], &depth[1], &depth[2], &levels[0], &levels[1], &levels[2], &low[0], &low[1]})
            target->destroy();
        glDeleteTextures(1, &ramp);
        glDeleteSamplers(1, &linear);
        glDeleteVertexArrays(1, &vertices);
    }

    void init() {
        if (!glow && !blur) return;
        namespace s = effect_shaders;
        half = link(shaders::screen, s::half);
        filtered = link(shaders::screen, s::filtered);
        stretch = link(shaders::screen, s::stretch);
        glCreateVertexArrays(1, &vertices);
        glCreateSamplers(1, &linear);
        for (GLenum wrap : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T}) glSamplerParameteri(linear, wrap, GL_CLAMP_TO_EDGE);
        glSamplerParameteri(linear, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glSamplerParameteri(linear, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        image.create(width / 2, height / 2);
        if (glow) {
            reduce = link(shaders::screen, s::reduce);
            bright = link(shaders::screen, s::bright);
            ring = link(shaders::screen, s::ring);
            merge = link(shaders::screen, s::merge);
            for (auto& level : levels) level.create(width / 4, height / 4);
            for (auto& level : low) level.create(width / 8, height / 8);
        }
        if (blur) {
            cross = link(shaders::screen, s::cross);
            plane = link(s::plane, s::stretch);
            opacity = link(shaders::screen, s::opacity);
            for (auto& level : depth) level.create(width / 2, height / 2);
            // Zero on the near half. The far half rises linearly, or with the
            // fourth power, over 31 steps. Only the red channel is used.
            std::array<std::uint8_t, 64 * 2 * 4> texels{};
            for (int i = 32; i < 64; ++i) {
                const float x = float(i - 32) / 31.f;
                const auto value = std::uint8_t(255.f * (blur->quartic ? x * x * x * x : x));
                texels[4 * i] = texels[4 * (64 + i)] = value;
            }
            glCreateTextures(GL_TEXTURE_2D, 1, &ramp);
            glTextureStorage2D(ramp, 1, GL_RGBA8, 64, 2);
            glTextureSubImage2D(ramp, 0, 0, 0, 64, 2, GL_RGBA, GL_UNSIGNED_BYTE, texels.data());
        }
    }

    void run(GLuint program, const Target& output, std::initializer_list<GLuint> inputs) const {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, output.frame);
        glViewport(0, 0, output.width, output.height);
        glUseProgram(program);
        GLuint unit = 0;
        for (GLuint texture : inputs) glBindTextureUnit(unit++, texture);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }

    void drawRing(const Target& source, const Target& output, float radius, int taps, int first,
                  TapWeight weight) const {
        const auto offsets = circle(radius, taps, first, source);
        glProgramUniform2fv(ring, 0, 8, offsets.data());
        glProgramUniform1i(ring, 8, weight.weight);
        glProgramUniform1i(ring, 9, weight.halve);
        run(ring, output, {source.texture});
    }

    // Returns the glow at 152x114, from the half-size image.
    const Target& makeGlow() const {
        const auto& [a, b, c] = levels;
        glProgramUniform2f(reduce, 0, float(a.width), float(a.height));
        run(reduce, a, {image.texture});
        run(filtered, b, {a.texture});
        // The bright pass scales the unfiltered image by the filtered copy's luma.
        blendWith(GL_ZERO, GL_SRC_COLOR);
        glProgramUniform3iv(bright, 0, 1, glow->threshold.data());
        run(bright, a, {b.texture});
        glDisablei(GL_BLEND, 0);
        run(filtered, b, {a.texture});
        drawRing(b, c, glow->radius, 8, 0, glow->first);
        run(filtered, a, {c.texture});
        run(half, low[0], {c.texture});
        for (int i = 0; i < int(glow->rings.size()); ++i) {
            for (int part = 0; part <= i; ++part) {
                if (i || part) blendWith(GL_ONE, GL_ONE);
                drawRing(low[0], low[1], glow->ringRadius, 8 * (i + 1), 8 * part, glow->rings[i]);
            }
        }
        glDisablei(GL_BLEND, 0);
        run(filtered, low[0], {low[1].texture});
        glProgramUniform2iv(merge, 0, 1, glow->merge.data());
        run(merge, b, {a.texture, low[0].texture});
        run(filtered, c, {b.texture});
        return c;
    }

    // Returns the blurred image at 304x228, with the blend opacity in alpha
    // when it varies with depth.
    const Target& makeBlur(GLuint sceneDepth, const View& view) const {
        GLuint source = image.texture;
        if (!blur->plane) {
            const float spread = blur->range * .5f;
            const auto fog =
                fogRegisters(blur->center - spread, blur->center + spread, view.nearPlane, view.farPlane);
            glProgramUniform4fv(opacity, 0, 1, fog.data());
            run(opacity, depth[0], {sceneDepth, ramp});
            run(filtered, depth[1], {depth[0].texture});
            run(filtered, depth[0], {image.texture});
            source = depth[0].texture;
        }
        // Four taps of a quarter each: a constant of 64, doubled and halved.
        const auto weight = tapWeight(64);
        glProgramUniform2f(cross, 0, blur->radius / float(image.width), blur->radius / float(image.height));
        glProgramUniform2i(cross, 1, weight.weight, 0);
        glProgramUniform1i(cross, 2, weight.halve);
        glProgramUniform1i(cross, 3, blur->plane ? 0 : lerpWeight(blur->far));
        run(cross, depth[2], {source, depth[1].texture});
        return depth[2];
    }

    void apply(GLuint target, GLuint color, GLuint sceneDepth, const View& view) const {
        if (!glow && !blur) return;
        const State state;
        glBindVertexArray(vertices);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glDisablei(GL_BLEND, 0);
        glDisablei(GL_SCISSOR_TEST, 0);
        glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        for (GLuint unit : {0u, 1u}) glBindSampler(unit, linear);

        // Both effects start from the same half-size copy of the finished world.
        run(half, image, {color});
        const Target* glowing = glow ? &makeGlow() : nullptr;
        const Target* blurred = blur ? &makeBlur(sceneDepth, view) : nullptr;

        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target);
        glViewport(0, 0, width, height);
        glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
        constexpr GLint identity[] = {256, 256, 256};
        if (blurred) {
            blendWith(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            const GLuint program = blur->plane ? plane : stretch;
            glUseProgram(program);
            glProgramUniform3iv(program, 2, 1, identity);
            glProgramUniform1i(program, 3, blur->plane ? blur->far : -1);
            if (blur->plane) {
                // Depth tested, so only pixels beyond the plane blur.
                glProgramUniform2f(plane, 0, view.projection[10], view.projection[11]);
                glProgramUniform1f(plane, 1, blur->center + blur->range * .5f);
                glEnable(GL_DEPTH_TEST);
                glDepthFunc(GL_LEQUAL);
                glDepthMask(GL_FALSE);
            }
            glBindTextureUnit(0, blurred->texture);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            glDisable(GL_DEPTH_TEST);
        }
        if (glowing) {
            blendWith(GL_ONE_MINUS_DST_COLOR, GL_ONE);
            glUseProgram(stretch);
            glProgramUniform3iv(stretch, 2, 1, glow->tint.data());
            glProgramUniform1i(stretch, 3, 255);
            glBindTextureUnit(0, glowing->texture);
            glDrawArrays(GL_TRIANGLES, 0, 3);
        }
    }
};

CourseEffects::CourseEffects(const Archive& members, bool glow) : impl(std::make_unique<Impl>(members, glow)) {}
CourseEffects::~CourseEffects() = default;
void CourseEffects::init() { impl->init(); }
void CourseEffects::apply(unsigned target, unsigned color, unsigned depth, const View& view) {
    impl->apply(target, color, depth, view);
}

}  // namespace native::course
