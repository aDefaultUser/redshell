#include "hud_map.hpp"

#include "course_assets.hpp"
#include "course_model.hpp"

#define GL_GLEXT_PROTOTYPES
#include <GL/gl.h>
#include <GL/glext.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <vector>

namespace native::race {
namespace {

constexpr int size = 440;  // The map is drawn at twice the texture size, then halved.

// The map camera looks straight down. Depth falls linearly with height with
// the same coefficients for every course.
constexpr auto modelVertex = R"(#version 450
layout(location=0) in vec4 position;
layout(location=1) in vec4 color;
layout(location=0) uniform vec4 frame;  // center x, center z, 2 / extent, mirror sign
out vec4 shade;
void main() {
    float x = (position.x - frame.x) * frame.z * frame.w;
    float y = (position.z - frame.y) * frame.z;
    gl_Position = vec4(x, y, 0.5792988 - 8.414024e-6 * position.y, 1);
    shade = color;
}
)";

constexpr auto modelFragment = R"(#version 450
in vec4 shade;
out vec4 color;
void main() { color = shade; }
)";

constexpr auto screenVertex = R"(#version 450
void main() {
    vec2 corner = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(corner * 2. - 1., 0., 1.);
}
)";

// Common helpers for the copy and combiner passes, in the reference's
// eight-bit rounding.
constexpr auto passCommon = R"(#version 450
layout(binding=0) uniform sampler2D first;
layout(binding=1) uniform sampler2D second;
layout(location=0) uniform int mode;
out vec4 color;
const int last = 439;
ivec4 to_int(vec4 c) { return ivec4(round(clamp(c, 0.0, 1.0) * 255.0)); }
vec4 at(sampler2D image, ivec2 p) { return texelFetch(image, clamp(p, ivec2(0), ivec2(last)), 0); }
// The depth copy keeps the 24-bit depth as red, green and blue bytes with an
// opaque alpha. Its first two indirect components are that alpha and blue.
ivec2 depthBytes(ivec2 p) {
    uint z = uint(clamp(round(at(second, p).r * 16777216.0), 0.0, 16777215.0));
    return ivec2(255, z & 255u);
}
// The 32-column ramp holds floor(i * 255 / 31). Coordinates are in texels.
float ramp(float s) {
    float x = clamp(s - 0.5, 0.0, 31.0);
    float i = min(floor(x), 30.0);
    float a = floor(i * 255.0 / 31.0) / 255.0, b = floor((i + 1.0) * 255.0 / 31.0) / 255.0;
    return mix(a, b, x - i);
}
// Three indirect lookups of the depth copy: the two neighbors two texels
// away on one axis subtract, the center adds twice as much, from -320. On a
// slope the low depth byte varies quickly, which marks the whole surface.
int edge(ivec2 p, ivec2 axis) {
    ivec2 low = depthBytes(p - 2 * axis), high = depthBytes(p + 2 * axis), center = depthBytes(p);
    float s = -320.0;
    s = (-0.25 * float(low.x) - 64.0 * float(low.y)) + s;
    s = (-0.25 * float(high.x) - 64.0 * float(high.y)) + s;
    s = (0.5 * float(center.x) + 128.0 * float(center.y)) + s;
    return to_int(vec4(ramp(s))).r;
}
vec4 blurred(ivec2 p) {
    vec4 c = at(first, p) * 22.0;
    c = at(first, p - ivec2(0, 1)) * 21.0 + c;
    c += at(first, p + ivec2(0, 1)) * 21.0;
    return clamp(c / 64.0, 0.0, 1.0);
}
int tap(vec2 offset) {
    vec2 uv = (gl_FragCoord.xy + offset) / 440.0;
    return to_int(texture(first, uv)).r;
}
void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    vec4 efb = at(first, p);
    if (mode == 1) {  // Horizontal edges, then vertical edges with a logical OR; the alpha stays.
        color = vec4(vec3(float(edge(p, ivec2(1, 0)) | edge(p, ivec2(0, 1))) / 255.0), efb.a);
    } else if (mode == 2) {  // Vertical copy filter of 21, 22 and 21 sixty-fourths.
        color = blurred(p);
    } else if (mode == 3) {  // The vertical edges plus four taps of the blurred horizontal edges.
        int sum = tap(vec2(1.2, 0)) + tap(vec2(0, 1.2)) + tap(vec2(-1.2, 0)) + tap(vec2(0, -1.2));
        vec4 dst = at(second, p);
        int value = min(min(sum, 255) + to_int(dst).r, 255);
        color = vec4(vec3(float(value) / 255.0), dst.a);
    } else if (mode == 4) {  // Restore the model color, then blend gray by the outline.
        vec4 model = at(second, p);
        float a = float(to_int(efb).r) / 255.0;
        vec3 gray = vec3(50.0 / 255.0);
        color = vec4(gray * a + model.rgb * (1.0 - a), a * a + model.a * (1.0 - a));
    } else {  // Half-size copy: the mean of each two by two block.
        ivec2 s = 2 * p;
        color = (at(first, s) + at(first, s + ivec2(1, 0)) + at(first, s + ivec2(0, 1)) + at(first, s + ivec2(1, 1))) * 0.25;
    }
}
)";

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

GLuint link(const char* vertex, const char* fragment) {
    const GLuint program = glCreateProgram();
    for (auto [kind, source] : {std::pair{GL_VERTEX_SHADER, vertex}, {GL_FRAGMENT_SHADER, fragment}}) {
        const GLuint shader = glCreateShader(kind);
        glShaderSource(shader, 1, &source, nullptr);
        glCompileShader(shader);
        GLint ok{};
        glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char log[2048]{};
            glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
            glDeleteShader(shader);
            glDeleteProgram(program);
            throw std::runtime_error(log);
        }
        glAttachShader(program, shader);
        glDeleteShader(shader);
    }
    glLinkProgram(program);
    GLint ok{};
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    require(ok, "HUD map shader link failed");
    return program;
}

GLuint image(int width, int height, GLenum format) {
    GLuint id{};
    glCreateTextures(GL_TEXTURE_2D, 1, &id);
    glTextureStorage2D(id, 1, format, width, height);
    glTextureParameteri(id, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTextureParameteri(id, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(id, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(id, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return id;
}

// Some custom course maps omit the corner markers. Their geometry bounds
// stand in for the rectangle then; the original behavior there is unobserved.
MapFrame mapFrame(const course::Model& model, bool mirror) {
    std::array<float, 2> low{}, high{};
    bool found[2]{};
    for (const auto& bone : model.bones) {
        if (bone.name == "posLD") low = {bone.translation[0], bone.translation[2]}, found[0] = true;
        if (bone.name == "posRU") high = {bone.translation[0], bone.translation[2]}, found[1] = true;
    }
    if (!found[0] || !found[1]) {
        low = {INFINITY, INFINITY};
        high = {-INFINITY, -INFINITY};
        for (const auto& draw : model.draws)
            for (const auto& v : draw.triangles)
                for (unsigned axis = 0; axis < 2; ++axis) {
                    low[axis] = std::min(low[axis], v.position[axis * 2]);
                    high[axis] = std::max(high[axis], v.position[axis * 2]);
                }
    }
    MapFrame frame;
    frame.centerX = (low[0] + high[0]) * 0.5f;
    frame.centerZ = (low[1] + high[1]) * 0.5f;
    frame.extent = std::max(std::fabs(high[0] - low[0]), std::fabs(high[1] - low[1]));
    frame.mirror = mirror;
    return frame;
}

// Restores what the map passes change.
class SavedState {
public:
    SavedState() {
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
        glGetIntegerv(GL_CURRENT_PROGRAM, &program);
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vertices);
        glGetIntegerv(GL_VIEWPORT, viewport);
        glGetIntegerv(GL_CLIP_ORIGIN, &origin);
        glGetIntegerv(GL_CLIP_DEPTH_MODE, &depthMode);
        glGetIntegerv(GL_DEPTH_FUNC, &depthFunc);
        glGetBooleanv(GL_DEPTH_WRITEMASK, &depthMask);
        glGetBooleani_v(GL_COLOR_WRITEMASK, 0, mask);
        glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
        for (unsigned i = 0; i < 2; ++i) {
            glActiveTexture(GL_TEXTURE0 + i);
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &textures[i]);
            glGetIntegerv(GL_SAMPLER_BINDING, &samplers[i]);
            glBindSampler(i, 0);
        }
        for (unsigned i = 0; i < std::size(caps); ++i) enabled[i] = glIsEnabled(caps[i]);
        for (auto cap : caps) glDisable(cap);
        glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
        glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    }
    ~SavedState() {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
        glUseProgram(program);
        glBindVertexArray(vertices);
        glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
        glClipControl(origin, depthMode);
        glDepthFunc(depthFunc);
        glDepthMask(depthMask);
        glColorMaski(0, mask[0], mask[1], mask[2], mask[3]);
        for (unsigned i = 0; i < 2; ++i) {
            glActiveTexture(GL_TEXTURE0 + i);
            glBindTexture(GL_TEXTURE_2D, textures[i]);
            glBindSampler(i, samplers[i]);
        }
        glActiveTexture(active);
        for (unsigned i = 0; i < std::size(caps); ++i) enabled[i] ? glEnable(caps[i]) : glDisable(caps[i]);
    }
    SavedState(const SavedState&) = delete;
    SavedState& operator=(const SavedState&) = delete;

private:
    static constexpr GLenum caps[] = {GL_DEPTH_TEST, GL_CULL_FACE, GL_BLEND, GL_SCISSOR_TEST, GL_STENCIL_TEST,
                                      GL_FRAMEBUFFER_SRGB};
    GLint draw{}, read{}, program{}, vertices{}, viewport[4]{}, origin{}, depthMode{}, depthFunc{}, active{};
    GLint textures[2]{}, samplers[2]{};
    GLboolean depthMask{}, mask[4]{}, enabled[std::size(caps)]{};
};

}  // namespace

std::array<float, 2> MapFrame::uv(float x, float z) const {
    const float u = (x - centerX) / extent;
    return {0.5f + (mirror ? -u : u), 0.5f + (z - centerZ) / extent};
}

struct HudMap::Impl {
    MapFrame frame;
    GLuint result{};
    bool available{};
    ~Impl() { glDeleteTextures(1, &result); }
};

HudMap::HudMap(const course::CourseAssets& assets, bool mirror) : impl(std::make_unique<Impl>()) {
    const auto* brres = assets.find("map_model.brres");
    if (!brres) return;
    const auto model = course::loadModel(*brres);
    impl->frame = mapFrame(model, mirror);

    struct Point {
        float position[4];
        float color[4];
    };
    std::vector<Point> points;
    for (const auto& draw : model.draws)
        for (const auto& v : draw.triangles)
            points.push_back({{v.position[0], v.position[1], v.position[2], 1},
                              {v.color[0] / 255.f, v.color[1] / 255.f, v.color[2] / 255.f, v.color[3] / 255.f}});
    if (points.empty() || !(impl->frame.extent > 0) || !std::isfinite(impl->frame.extent)) return;
    impl->available = true;

    const SavedState saved;
    const GLuint draw = link(modelVertex, modelFragment), pass = link(screenVertex, passCommon);
    GLuint vao{}, buffer{}, depth{}, framebuffer{};
    glCreateVertexArrays(1, &vao);
    glCreateBuffers(1, &buffer);
    glNamedBufferData(buffer, GLsizeiptr(points.size() * sizeof(Point)), points.data(), GL_STATIC_DRAW);
    glVertexArrayVertexBuffer(vao, 0, buffer, 0, sizeof(Point));
    for (GLuint i = 0; i < 2; ++i) {
        glEnableVertexArrayAttrib(vao, i);
        glVertexArrayAttribFormat(vao, i, 4, GL_FLOAT, GL_FALSE, i * 4 * sizeof(float));
        glVertexArrayAttribBinding(vao, i, 0);
    }
    // Images: the model color (T1), the working copy, two copy targets and the depth.
    GLuint model1 = image(size, size, GL_RGBA8), work = image(size, size, GL_RGBA8),
           copy = image(size, size, GL_RGBA8), other = image(size, size, GL_RGBA8);
    glCreateTextures(GL_TEXTURE_2D, 1, &depth);
    glTextureStorage2D(depth, 1, GL_DEPTH_COMPONENT32F, size, size);
    glTextureParameteri(depth, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTextureParameteri(depth, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    impl->result = image(size / 2, size / 2, GL_RGBA8);
    glCreateFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);

    auto target = [&](GLuint color, bool withDepth) {
        glNamedFramebufferTexture(framebuffer, GL_COLOR_ATTACHMENT0, color, 0);
        glNamedFramebufferTexture(framebuffer, GL_DEPTH_ATTACHMENT, withDepth ? depth : 0, 0);
        require(glCheckNamedFramebufferStatus(framebuffer, GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
                "Incomplete map target");
    };
    auto run = [&](int mode, GLuint output, GLuint first, GLuint second, int width = size) {
        target(output, false);
        glViewport(0, 0, width, width);
        glUseProgram(pass);
        glUniform1i(0, mode);
        glBindTextureUnit(0, first);
        glBindTextureUnit(1, second);
        glBindVertexArray(vao);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    };

    // The model, white on a transparent black clear.
    target(model1, true);
    glViewport(0, 0, size, size);
    constexpr float clear[4]{}, far = 1;
    glClearNamedFramebufferfv(framebuffer, GL_COLOR, 0, clear);
    glClearNamedFramebufferfv(framebuffer, GL_DEPTH, 0, &far);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_TRUE);
    glUseProgram(draw);
    const auto& f = impl->frame;
    glUniform4f(0, f.centerX, f.centerZ, 2.f / f.extent, mirror ? -1.f : 1.f);
    glBindVertexArray(vao);
    glDrawArrays(GL_TRIANGLES, 0, GLsizei(points.size()));
    glDisable(GL_DEPTH_TEST);

    run(1, work, model1, depth);    // Edges in both directions, keeping the model alpha
    run(2, copy, work, 0);          // Blurred copy
    run(3, other, copy, work);      // The edges plus four taps of the blurred copy
    run(2, copy, other, 0);         // Blurred outline mask
    run(4, work, copy, model1);     // Model color with the gray outline
    run(5, impl->result, work, 0, size / 2);

    glDeleteFramebuffers(1, &framebuffer);
    for (GLuint t : {model1, work, copy, other, depth}) glDeleteTextures(1, &t);
    glDeleteBuffers(1, &buffer);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(draw);
    glDeleteProgram(pass);
}

HudMap::~HudMap() = default;
bool HudMap::available() const { return impl->available; }
unsigned HudMap::texture() const { return impl->result; }
const MapFrame& HudMap::frame() const { return impl->frame; }

}  // namespace native::race
