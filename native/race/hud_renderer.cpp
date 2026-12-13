#include "hud_renderer.hpp"

#define GL_GLEXT_PROTOTYPES
#include <GL/gl.h>
#include <GL/glext.h>

#include <array>
#include <map>
#include <stdexcept>
#include <vector>

namespace native::race {
namespace {

constexpr auto vertexSource = R"(#version 450
layout(location=0) in vec4 point;
layout(location=1) in vec4 color;
out vec2 uv;
out vec4 tint;
void main() {
    gl_Position = vec4(point.xy, 0, 1);
    uv = point.zw;
    tint = color;
}
)";

// The same integer combiner arithmetic as the menu renderer: the color ramp
// and the following multiply each round to eight bits.
constexpr auto fragmentSource = R"(#version 450
in vec2 uv;
in vec4 tint;
layout(location=0,index=0) out vec4 color;
layout(location=0,index=1) out vec4 blend;
layout(binding=0) uniform sampler2D image;
layout(location=0) uniform ivec4 dark;
layout(location=1) uniform ivec4 light;
layout(location=2) uniform ivec4 factor;
layout(location=3) uniform int paint;
layout(location=4) uniform bool intensity;
ivec4 channel(vec4 rgba) { return ivec4(round(clamp(rgba,0.0,1.0) * 255.0)); }
ivec4 ramp(ivec4 a, ivec4 b, ivec4 c) {
    ivec4 weight = c + (c >> 7);
    return (a * (256-weight) + b * weight + 128) >> 8;
}
ivec4 scale(ivec4 color, ivec4 weight) {
    return (color * (weight + (weight >> 7)) + 128) >> 8;
}
void main() {
    vec2 size = vec2(textureSize(image,0));
    vec4 texel = texture(image, (uv * size) / size);
    if (intensity) texel.rgb = vec3(clamp(dot(texel.rgb, vec3(0.257, 0.504, 0.098)) + 16.0 / 255.0, 0.0, 1.0));
    ivec4 value = ramp(dark, light, channel(texel));
    value = scale(value, paint == 2 ? factor : channel(tint));
    color = vec4(value) / 255.0;
    blend = vec4(0,0,0,color.a);
}
)";

GLuint compile(GLenum kind, const char* source) {
    const GLuint shader = glCreateShader(kind);
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint ok{};
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048]{};
        glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
        glDeleteShader(shader);
        throw std::runtime_error(log);
    }
    return shader;
}

struct Point {
    float x, y, u, v;
    std::array<float, 4> color;
};

GLint wrap(menu::Wrap mode) {
    switch (mode) {
        case menu::Wrap::repeat: return GL_REPEAT;
        case menu::Wrap::mirror: return GL_MIRRORED_REPEAT;
        default: return GL_CLAMP_TO_EDGE;
    }
}

// Every state the HUD pass sets, restored when the pass ends.
class SavedState {
public:
    SavedState() {
        glGetIntegerv(GL_CURRENT_PROGRAM, &program);
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vertices);
        glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
        glActiveTexture(GL_TEXTURE0);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
        glGetIntegerv(GL_SAMPLER_BINDING, &sampler);
        glGetIntegerv(GL_VIEWPORT, viewport.data());
        glGetIntegerv(GL_SCISSOR_BOX, scissorBox.data());
        glGetBooleani_v(GL_COLOR_WRITEMASK, 0, mask.data());
        glGetIntegerv(GL_BLEND_SRC_RGB, &blendFunc[0]);
        glGetIntegerv(GL_BLEND_DST_RGB, &blendFunc[1]);
        glGetIntegerv(GL_BLEND_SRC_ALPHA, &blendFunc[2]);
        glGetIntegerv(GL_BLEND_DST_ALPHA, &blendFunc[3]);
        glGetIntegerv(GL_BLEND_EQUATION_RGB, &equation[0]);
        glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &equation[1]);
        for (unsigned i = 0; i < caps.size(); ++i) enabled[i] = glIsEnabled(caps[i]);
        blend = glIsEnabledi(GL_BLEND, 0);
        glGetIntegerv(GL_POLYGON_MODE, polygon.data());
    }
    ~SavedState() {
        glUseProgram(program);
        glBindVertexArray(vertices);
        glBindTexture(GL_TEXTURE_2D, texture);
        glBindSampler(0, sampler);
        glActiveTexture(active);
        glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
        glScissor(scissorBox[0], scissorBox[1], scissorBox[2], scissorBox[3]);
        glColorMaski(0, mask[0], mask[1], mask[2], mask[3]);
        glBlendFuncSeparatei(0, blendFunc[0], blendFunc[1], blendFunc[2], blendFunc[3]);
        glBlendEquationSeparatei(0, equation[0], equation[1]);
        for (unsigned i = 0; i < caps.size(); ++i) enabled[i] ? glEnable(caps[i]) : glDisable(caps[i]);
        blend ? glEnablei(GL_BLEND, 0) : glDisablei(GL_BLEND, 0);
        glPolygonMode(GL_FRONT_AND_BACK, polygon[0]);
    }
    SavedState(const SavedState&) = delete;
    SavedState& operator=(const SavedState&) = delete;

private:
    static constexpr std::array<GLenum, 5> caps{GL_DEPTH_TEST, GL_CULL_FACE, GL_SCISSOR_TEST, GL_STENCIL_TEST,
                                                GL_FRAMEBUFFER_SRGB};
    GLint program{}, vertices{}, active{}, texture{}, sampler{};
    std::array<GLint, 4> viewport{}, scissorBox{}, blendFunc{};
    std::array<GLint, 2> equation{}, polygon{};
    std::array<GLboolean, 4> mask{};
    std::array<GLboolean, caps.size()> enabled{};
    GLboolean blend{};
};

}  // namespace

struct HudRenderer::Data {
    GLuint program{}, vao{}, buffer{};
    std::array<GLuint, 9> samplers{};
    std::map<std::string, GLuint, std::less<>> images;
    std::map<std::string, std::pair<GLuint, bool>, std::less<>> external;
    std::vector<Point> points;

    ~Data() {
        for (auto& [name, id] : images) glDeleteTextures(1, &id);
        glDeleteSamplers(GLsizei(samplers.size()), samplers.data());
        glDeleteBuffers(1, &buffer);
        glDeleteVertexArrays(1, &vao);
        glDeleteProgram(program);
    }

    std::pair<GLuint, bool> lookup(const std::string& name) const {
        if (auto found = external.find(name); found != external.end()) return found->second;
        if (auto found = images.find(name); found != images.end()) return {found->second, false};
        throw std::out_of_range("Missing HUD image " + name);
    }
};

HudRenderer::HudRenderer() : data(std::make_unique<Data>()) {
    auto& d = *data;
    d.program = glCreateProgram();
    for (auto [kind, source] : {std::pair{GL_VERTEX_SHADER, vertexSource}, {GL_FRAGMENT_SHADER, fragmentSource}}) {
        const GLuint shader = compile(kind, source);
        glAttachShader(d.program, shader);
        glDeleteShader(shader);
    }
    glLinkProgram(d.program);
    GLint ok{};
    glGetProgramiv(d.program, GL_LINK_STATUS, &ok);
    if (!ok) throw std::runtime_error("HUD shader link failed");
    glCreateVertexArrays(1, &d.vao);
    glCreateBuffers(1, &d.buffer);
    glVertexArrayVertexBuffer(d.vao, 0, d.buffer, 0, sizeof(Point));
    glEnableVertexArrayAttrib(d.vao, 0);
    glEnableVertexArrayAttrib(d.vao, 1);
    glVertexArrayAttribFormat(d.vao, 0, 4, GL_FLOAT, GL_FALSE, 0);
    glVertexArrayAttribFormat(d.vao, 1, 4, GL_FLOAT, GL_FALSE, offsetof(Point, color));
    glVertexArrayAttribBinding(d.vao, 0, 0);
    glVertexArrayAttribBinding(d.vao, 1, 0);
    glCreateSamplers(GLsizei(d.samplers.size()), d.samplers.data());
    for (unsigned i = 0; i < d.samplers.size(); ++i) {
        glSamplerParameteri(d.samplers[i], GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glSamplerParameteri(d.samplers[i], GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glSamplerParameteri(d.samplers[i], GL_TEXTURE_WRAP_S, wrap(menu::Wrap(i % 3)));
        glSamplerParameteri(d.samplers[i], GL_TEXTURE_WRAP_T, wrap(menu::Wrap(i / 3)));
    }
}

HudRenderer::~HudRenderer() = default;

bool HudRenderer::hasImage(const std::string& name) const {
    return data->images.contains(name) || data->external.contains(name);
}

void HudRenderer::setImage(const std::string& name, const Texture& texture) {
    if (texture.width <= 0 || texture.height <= 0 || texture.width > 4096 || texture.height > 4096 ||
        texture.rgba.size() != std::size_t(texture.width) * texture.height * 4)
        throw std::invalid_argument("Invalid HUD image " + name);
    auto& id = data->images[name];
    if (id) glDeleteTextures(1, &id);
    glCreateTextures(GL_TEXTURE_2D, 1, &id);
    glTextureStorage2D(id, 1, GL_RGBA8, texture.width, texture.height);
    GLint alignment{};
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTextureSubImage2D(id, 0, 0, 0, texture.width, texture.height, GL_RGBA, GL_UNSIGNED_BYTE, texture.rgba.data());
    glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
}

void HudRenderer::setExternal(const std::string& name, unsigned texture, bool intensity) {
    data->external[name] = {texture, intensity};
}

void HudRenderer::draw(std::span<const menu::Quad> quads) {
    if (quads.empty()) return;
    auto& d = *data;
    d.points.clear();
    for (const auto& quad : quads) {
        if (quad.paint != menu::Paint::texture && quad.paint != menu::Paint::glyph)
            throw std::invalid_argument("Unsupported HUD paint");
        for (int index : {0, 1, 2, 0, 2, 3}) {
            const auto& v = quad.vertices[index];
            Point p{v.x, v.y, v.u, v.v, {}};
            for (unsigned k = 0; k < 4; ++k) p.color[k] = float(v.tint[k]) / 255.f;
            d.points.push_back(p);
        }
    }
    const SavedState saved;
    glUseProgram(d.program);
    glBindVertexArray(d.vao);
    glNamedBufferData(d.buffer, GLsizeiptr(d.points.size() * sizeof(Point)), d.points.data(), GL_STREAM_DRAW);
    glViewport(0, 0, 640, 528);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_FRAMEBUFFER_SRGB);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, 0, 608, 456);
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    // Layout materials blend color only. The destination alpha stays unchanged.
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
    glEnablei(GL_BLEND, 0);
    glBlendEquationSeparatei(0, GL_FUNC_ADD, GL_FUNC_ADD);
    glBlendFuncSeparatei(0, GL_SRC1_ALPHA, GL_ONE_MINUS_SRC1_ALPHA, GL_ZERO, GL_ONE);
    glActiveTexture(GL_TEXTURE0);
    for (std::size_t i = 0; i < quads.size(); ++i) {
        const auto& q = quads[i];
        glUniform4iv(0, 1, q.low.data());
        glUniform4iv(1, 1, q.high.data());
        glUniform4iv(2, 1, q.multiply.data());
        glUniform1i(3, int(q.paint));
        const auto [texture, intensity] = d.lookup(q.image);
        glUniform1i(4, intensity);
        glBindTextureUnit(0, texture);
        glBindSampler(0, d.samplers[unsigned(q.wrapU) + 3 * unsigned(q.wrapV)]);
        glDrawArrays(GL_TRIANGLES, GLint(6 * i), 6);
    }
}

}  // namespace native::race
