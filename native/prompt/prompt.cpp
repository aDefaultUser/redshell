#include "prompt.hpp"

#include "animation/prompt_animation.hpp"
#define GL_GLEXT_PROTOTYPES
#include <GL/gl.h>
#include <GL/glext.h>

#include <array>
#include <cmath>
#include <stdexcept>

namespace native {
namespace {
constexpr auto vertex = R"(#version 450
layout(location=0) in vec4 point;
out vec2 uv;
void main() {
    gl_Position = vec4(point.xy, 0, 1);
    uv = point.zw;
}
)";

constexpr auto fragment = R"(#version 450
in vec2 uv;
layout(location=0,index=0) out vec4 color;
layout(location=0,index=1) out vec4 blend;
uniform sampler2D sheet;
uniform int opacity;
uniform bool glow;
void main() {
    ivec4 sampleValue = ivec4(round(texture(sheet, uv)*255.0));
    int weight = opacity + (opacity >> 7);
    int alpha = (sampleValue.a * weight + 128) >> 8;
    blend = vec4(0,0,0,float(alpha)/255.0);
    color = vec4(glow ? vec3(255) : vec3(sampleValue.rgb), float(alpha))/255.0;
}
)";

void attach(GLuint program, GLenum type, const char* text) {
    GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &text, nullptr);
    glCompileShader(shader);
    GLint ok{};
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048]{};
        glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
        glDeleteShader(shader);
        throw std::runtime_error(log);
    }
    glAttachShader(program, shader);
    glDeleteShader(shader);
}
struct Point {
    float x, y, u, v;
};
float fixed(float x) { return std::trunc(64.f * x) / 64.f; }
}  // namespace

struct PressStart::Data {
    float center;
    GLuint buffer{}, array{}, program{}, sheet{};
    GLint opacity{}, glow{};
    std::vector<Point> line, transformed;
    ~Data() {
        glDeleteTextures(1, &sheet);
        glDeleteProgram(program);
        glDeleteBuffers(1, &buffer);
        glDeleteVertexArrays(1, &array);
    }

    void text(const Font& font, std::u16string_view message) {
        const auto& atlas = font.sheets.at(0);
        float scale = 32.f / font.width, width = 0.f, cursor = 0.f;
        for (char16_t c : message) width += font.lookup(c).advance * scale;
        for (char16_t c : message) {
            auto g = font.lookup(c);
            if (g.sheet != 0) throw std::runtime_error("Unsupported title prompt font sheet");
            const float left = cursor - width * .5f + g.left * scale;
            const float right = left + g.width * scale;
            cursor += g.advance * scale;
            if (!g.width) continue;
            const float u0 = float(g.x - 1) / atlas.width, u1 = float(g.x - 1 + g.width) / atlas.width;
            const float v0 = float(g.y - 1) / atlas.height, v1 = float(g.y - 1 + font.cellHeight) / atlas.height;
            const Point tl{fixed(left), 16, u0, v0}, tr{fixed(right), 16, u1, v0};
            const Point bl{fixed(left), -16, u0, v1}, br{fixed(right), -16, u1, v1};
            line.insert(line.end(), {tl, tr, br, tl, br, bl});
        }
        transformed.resize(line.size());
        glGenTextures(1, &sheet);
        glBindTexture(GL_TEXTURE_2D, sheet);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, atlas.width, atlas.height, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                     atlas.rgba.data());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }

    void layer(prompt::Layer style, bool light) {
        if (!style.alpha) return;
        for (size_t i = 0; i < line.size(); ++i) {
            Point p = line[i];
            const auto clip = prompt::project(style, p.x, p.y, -center);
            p.x = clip.x;
            p.y = clip.y;
            transformed[i] = p;
        }
        glUniform1i(opacity, style.alpha);
        glUniform1i(glow, light);
        glBufferData(GL_ARRAY_BUFFER, transformed.size() * sizeof(Point), transformed.data(), GL_STREAM_DRAW);
        glDrawArrays(GL_TRIANGLES, 0, static_cast<int>(transformed.size()));
    }
};

PressStart::PressStart(const Font& font, std::u16string_view message, float center) : d(std::make_unique<Data>()) {
    d->center = center;
    d->text(font, message);
    d->program = glCreateProgram();
    attach(d->program, GL_VERTEX_SHADER, vertex);
    attach(d->program, GL_FRAGMENT_SHADER, fragment);
    glLinkProgram(d->program);
    GLint ok{};
    glGetProgramiv(d->program, GL_LINK_STATUS, &ok);
    if (!ok) throw std::runtime_error("Title prompt program failed to link");
    d->opacity = glGetUniformLocation(d->program, "opacity");
    d->glow = glGetUniformLocation(d->program, "glow");
    glGenVertexArrays(1, &d->array);
    glGenBuffers(1, &d->buffer);
}
PressStart::~PressStart() = default;
void PressStart::draw(float elapsed) {
    GLint program, array, buffer;
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &array);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &buffer);
    glViewport(0, 0, 640, 528);
    glBindVertexArray(d->array);
    glBindBuffer(GL_ARRAY_BUFFER, d->buffer);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(Point), nullptr);
    glUseProgram(d->program);
    glBindTexture(GL_TEXTURE_2D, d->sheet);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC1_ALPHA, GL_ONE_MINUS_SRC1_ALPHA);
    const auto style = prompt::idle(elapsed);
    d->layer(style.base, false);
    d->layer(style.light, true);
    glDisable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBindVertexArray(array);
    glUseProgram(program);
    glViewport(0, 0, 608, 456);
}
}  // namespace native
