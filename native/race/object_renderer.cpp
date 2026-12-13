#include "object_renderer.hpp"

#include "course_assets.hpp"
#include "course_extensions.hpp"
#include "object_model.hpp"
#include "course_platforms.hpp"
#include "engine_class.hpp"
#include "item_presentation.hpp"
#include "moving_objects.hpp"
#include "object_shaders.hpp"
#include "race_frame.hpp"
#include "route.hpp"
#include "starting_signal.hpp"
#include "traffic.hpp"

#define GL_GLEXT_PROTOTYPES
#include <GL/glcorearb.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <map>
#include <numbers>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace native::race {
namespace {

using object::Matrix;
using object::Vector;

void require(bool condition, const char* reason) {
    if (!condition) throw std::runtime_error(std::string("Object renderer: ") + reason);
}

std::uint32_t bits(std::uint32_t value, unsigned first, unsigned count) {
    return (value >> first) & ((1u << count) - 1);
}

// Object kinds that only spawn effects or sounds have no model.
bool modelled(std::string_view name) {
    return name != "lensFX" && !name.starts_with("sound_") && name != "Hanabi" && !name.starts_with("Flash_");
}

// The flow table names each object identifier, and 0x20 bytes later its resource file.
std::map<unsigned, std::string> objectNames(const Bytes& flow, unsigned field = 0) {
    require(flow.size() >= 2, "truncated object table");
    const unsigned count = flow[0] << 8 | flow[1];
    require(flow.size() >= 2 + 0x74 * std::size_t(count), "truncated object table");
    std::map<unsigned, std::string> names;
    for (unsigned i = 0; i < count; ++i) {
        const auto* row = flow.data() + 2 + 0x74 * i;
        const auto* name = reinterpret_cast<const char*>(row + 2 + field);
        names[row[0] << 8 | row[1]] = std::string(name, strnlen(name, 0x20));
    }
    return names;
}

Matrix identity() { return {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}; }

Matrix placement(Vec3 position, Vec3 rotation, Vec3 scale) {
    object::Bone b;
    b.translation = {position.x, position.y, position.z};
    b.rotation = {rotation.x, rotation.y, rotation.z};
    b.scale = {scale.x, scale.y, scale.z};
    return object::localMatrix(b);
}

float length3(float x, float y, float z) { return std::sqrt(x * x + y * y + z * z); }

// Replace the rotation of an eye-space bone matrix as the billboard modes do,
// keeping the bone's scale. Perspective modes face the eye instead of the view plane.
void billboard(Matrix& m, unsigned mode) {
    if (mode == object::none) return;
    const Vector scale{length3(m[0], m[4], m[8]), length3(m[1], m[5], m[9]), length3(m[2], m[6], m[10])};
    auto normalize = [](Vec3 v) { return normalized(v); };
    const bool perspective = mode == object::perspective || mode == object::perspectiveRotate ||
                             mode == object::perspectiveUpright;
    const Vec3 front = perspective ? normalize({-m[3], -m[7], -m[11]}) : Vec3{0, 0, 1};
    Vec3 x, y, z;
    if (mode == object::standard || mode == object::perspective) {
        z = front;
        x = normalize(cross(Vec3{0, 1, 0}, z));
        y = cross(z, x);
    } else if (mode == object::rotate || mode == object::perspectiveRotate) {
        // Keep the roll of the bone's projected Y axis.
        const Vec3 up = perspective ? Vec3{m[1], m[5], m[9]} : Vec3{m[1], m[5], 0};
        z = front;
        y = normalize(up - z * dot(up, z));
        x = cross(y, z);
    } else {
        y = normalize({m[1], m[5], m[9]});
        x = normalize(cross(y, front));
        z = cross(x, y);
    }
    const Vec3 axes[3] = {x, y, z};
    for (unsigned c = 0; c < 3; ++c) {
        m[c] = axes[c].x * scale[c];
        m[4 + c] = axes[c].y * scale[c];
        m[8 + c] = axes[c].z * scale[c];
    }
}

// Inverse transpose of the upper 3x3, for lighting normals.
std::array<float, 9> normalMatrix(const Matrix& m) {
    std::array<float, 9> c{};
    for (unsigned r = 0; r < 3; ++r) {
        const unsigned a = 4 * ((r + 1) % 3), b = 4 * ((r + 2) % 3);
        for (unsigned k = 0; k < 3; ++k) {
            const unsigned p = (k + 1) % 3, q = (k + 2) % 3;
            c[3 * r + k] = m[a + p] * m[b + q] - m[a + q] * m[b + p];
        }
    }
    const float det = m[0] * c[0] + m[4] * c[3] + m[8] * c[6];
    if (det == 0) return c;
    for (auto& v : c) v /= det;
    return c;
}

// Texture matrices: scale, rotation and translation in one of two authoring conventions.
std::array<float, 6> srt(const object::Sampler& s, bool centered) {
    const auto [sn, cs] = object::sincosDegrees(s.rotation);
    const float x = s.scaleS, y = s.scaleT, u = s.translateS, v = s.translateT;
    if (centered) {
        const float a = x * cs, b = x * sn, c = -y * sn, d = y * cs;
        const float ox = .5f + u, oy = .5f - v;
        return {a, b, .5f - a * ox - b * oy, c, d, .5f - c * ox - d * oy};
    }
    if (s.rotation == 0) return {x, 0, -x * u, 0, y, 1.f - y * (1.f - v)};
    return {x * cs, x * sn, x * (.5f - .5f * (cs + sn) - u), -y * sn, y * cs, 1.f - y * (.5f + .5f * (cs - sn) - v)};
}

struct Light {
    std::array<float, 3> position{}, color{};
    std::array<std::uint8_t, 3> ambient{};
};

// Light sets pair light object k with ambient color k. Directional lights sit in eye space.
std::vector<Light> readLights(const course::CourseAssets& assets) {
    const Bytes* file = assets.find("posteffect/posteffect.blight");
    if (!file) file = assets.find("lightset/default.blight");
    require(file, "missing light set");
    const auto& b = *file;
    auto word = [&](std::size_t p) {
        require(p + 4 <= b.size(), "truncated light set");
        return std::uint32_t(b[p]) << 24 | std::uint32_t(b[p + 1]) << 16 | std::uint32_t(b[p + 2]) << 8 | b[p + 3];
    };
    auto real = [&](std::size_t p) {
        const float v = std::bit_cast<float>(word(p));
        require(std::isfinite(v), "invalid light");
        return v;
    };
    // Some custom exports leave the stored size at zero.
    require(word(0) == 0x4c474854 && word(4) <= b.size(), "bad light set");
    const unsigned count = word(16) >> 16, ambients = word(16) & 0xffff;
    const std::size_t table = 40 + 80 * std::size_t(count);
    std::vector<Light> lights(std::min(count, ambients));
    for (unsigned i = 0; i < lights.size(); ++i) {
        const std::size_t p = 40 + 80 * i;
        require(word(p) == 0x4c4f424a && word(p + 4) == 80, "bad light object");
        auto& l = lights[i];
        float x = real(p + 24) - real(p + 36), y = real(p + 28) - real(p + 40), z = real(p + 32) - real(p + 44);
        const float n = length3(x, y, z);
        if (n > 0) l.position = {x / n * 1e10f, y / n * 1e10f, z / n * 1e10f};
        for (unsigned c = 0; c < 3; ++c) {
            l.color[c] = int(std::clamp(real(p + 48) * b.at(p + 52 + c), 0.f, 255.f)) / 255.f;
            l.ambient[c] = b.at(table + 8 * i + c);
        }
    }
    return lights;
}

// std140 blocks shared with the shaders.
struct SceneBlock {
    float projection[4];
    float lightColor[8][4], lightPosition[8][4], lightDirection[8][4], cosine[8][4], distance[8][4];
};
struct PoseBlock {
    float position[384][4];
    float normal[384][4];
};
struct MaterialBlock {
    std::int32_t counts[4], control[2][4];
    float materialColor[2][4], ambientColor[2][4];
    std::int32_t texgen[8][4];
    float texMatrix[24][4], postMatrix[24][4];
    std::int32_t compare[4], stage[16][4], stageIndirect[16][4], swaps[4][4], registers[4][4], konst[4][4];
    std::int32_t texinfo[8][4], indirect[4][4];
    float indirectMatrix[6][4], coordinateScale[8][4];
    float fixedDepth[4];
};
constexpr unsigned maximumMatrices = 128;

std::int32_t signed11(std::uint32_t v) { return std::int32_t(v << 21) >> 21; }

GLint integer(GLenum name) {
    GLint value;
    glGetIntegerv(name, &value);
    return value;
}

void toggle(GLenum state, bool enabled) {
    if (enabled)
        glEnable(state);
    else
        glDisable(state);
}

// Capture everything this pass changes and put it back afterwards.
struct SavedState {
    GLint program = integer(GL_CURRENT_PROGRAM), vertices = integer(GL_VERTEX_ARRAY_BINDING);
    GLint active = integer(GL_ACTIVE_TEXTURE), front = integer(GL_FRONT_FACE), cull = integer(GL_CULL_FACE_MODE);
    GLint depth = integer(GL_DEPTH_FUNC), write = integer(GL_DEPTH_WRITEMASK);
    GLint origin = integer(GL_CLIP_ORIGIN), mode = integer(GL_CLIP_DEPTH_MODE);
    GLint uniform = integer(GL_UNIFORM_BUFFER_BINDING);
    GLboolean blend = glIsEnabledi(GL_BLEND, 0), scissor = glIsEnabledi(GL_SCISSOR_TEST, 0);
    static constexpr GLenum caps[] = {GL_DEPTH_TEST,          GL_CULL_FACE,        GL_DITHER,
                                      GL_STENCIL_TEST,        GL_COLOR_LOGIC_OP,   GL_RASTERIZER_DISCARD,
                                      GL_POLYGON_OFFSET_FILL, GL_DEPTH_CLAMP,      GL_FRAMEBUFFER_SRGB,
                                      GL_SAMPLE_ALPHA_TO_COVERAGE, GL_SAMPLE_ALPHA_TO_ONE, GL_SAMPLE_COVERAGE,
                                      GL_SAMPLE_MASK,         GL_PRIMITIVE_RESTART, GL_CLIP_DISTANCE0};
    static constexpr GLenum blendKeys[] = {GL_BLEND_SRC_RGB,   GL_BLEND_DST_RGB,      GL_BLEND_SRC_ALPHA,
                                           GL_BLEND_DST_ALPHA, GL_BLEND_EQUATION_RGB, GL_BLEND_EQUATION_ALPHA};
    GLboolean enabled[std::size(caps)]{}, mask[4]{};
    GLint equation[std::size(blendKeys)]{}, textures[8]{}, samplers[8]{};
    // Uniform blocks 0 to 2, which may be bound to a range of their buffer.
    struct Range {
        GLint buffer;
        GLint64 start, size;
    };
    Range blocks[3]{};
    GLint bounds[4]{}, polygon[2]{};
    GLfloat viewport[4]{};
    GLdouble range[2]{};

    SavedState() {
        glGetFloati_v(GL_VIEWPORT, 0, viewport);
        glGetIntegeri_v(GL_SCISSOR_BOX, 0, bounds);
        glGetIntegerv(GL_POLYGON_MODE, polygon);
        glGetDoublei_v(GL_DEPTH_RANGE, 0, range);
        glGetBooleani_v(GL_COLOR_WRITEMASK, 0, mask);
        for (unsigned i = 0; i < 8; ++i) {
            glGetIntegeri_v(GL_TEXTURE_BINDING_2D, i, &textures[i]);
            glGetIntegeri_v(GL_SAMPLER_BINDING, i, &samplers[i]);
        }
        for (GLuint i = 0; i < 3; ++i) {
            glGetIntegeri_v(GL_UNIFORM_BUFFER_BINDING, i, &blocks[i].buffer);
            glGetInteger64i_v(GL_UNIFORM_BUFFER_START, i, &blocks[i].start);
            glGetInteger64i_v(GL_UNIFORM_BUFFER_SIZE, i, &blocks[i].size);
        }
        for (unsigned i = 0; i < std::size(blendKeys); ++i) glGetIntegeri_v(blendKeys[i], 0, &equation[i]);
        for (unsigned i = 0; i < std::size(caps); ++i) {
            enabled[i] = glIsEnabled(caps[i]);
            glDisable(caps[i]);
        }
        glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
        glViewportIndexedf(0, 0, 0, 640, 528);
        glDepthRangeIndexed(0, 0, 1);
        glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
        glScissorIndexed(0, 0, 0, 608, 456);
        glEnablei(GL_SCISSOR_TEST, 0);
        glFrontFace(GL_CCW);
    }

    ~SavedState() {
        glBindVertexArray(vertices);
        glUseProgram(program);
        for (unsigned i = 0; i < 8; ++i) {
            glActiveTexture(GL_TEXTURE0 + i);
            glBindTexture(GL_TEXTURE_2D, textures[i]);
            glBindSampler(i, samplers[i]);
        }
        glActiveTexture(active);
        for (GLuint i = 0; i < 3; ++i) {
            const auto& b = blocks[i];
            if (b.size > 0)
                glBindBufferRange(GL_UNIFORM_BUFFER, i, GLuint(b.buffer), b.start, b.size);
            else
                glBindBufferBase(GL_UNIFORM_BUFFER, i, GLuint(b.buffer));
        }
        glBindBuffer(GL_UNIFORM_BUFFER, uniform);
        glViewportIndexedfv(0, viewport);
        glScissorIndexedv(0, bounds);
        glPolygonMode(GL_FRONT_AND_BACK, polygon[0]);
        glClipControl(origin, mode);
        glDepthRangeIndexed(0, range[0], range[1]);
        glFrontFace(front);
        glCullFace(cull);
        glDepthFunc(depth);
        glDepthMask(write);
        glBlendFuncSeparatei(0, equation[0], equation[1], equation[2], equation[3]);
        glBlendEquationSeparatei(0, equation[4], equation[5]);
        glColorMaski(0, mask[0], mask[1], mask[2], mask[3]);
        if (blend)
            glEnablei(GL_BLEND, 0);
        else
            glDisablei(GL_BLEND, 0);
        if (scissor)
            glEnablei(GL_SCISSOR_TEST, 0);
        else
            glDisablei(GL_SCISSOR_TEST, 0);
        for (unsigned i = 0; i < std::size(caps); ++i) toggle(caps[i], enabled[i]);
    }
};

struct Unpack {
    GLint previous = integer(GL_PIXEL_UNPACK_BUFFER_BINDING);
    static constexpr GLenum keys[] = {GL_UNPACK_ALIGNMENT, GL_UNPACK_ROW_LENGTH, GL_UNPACK_SKIP_ROWS,
                                      GL_UNPACK_SKIP_PIXELS};
    GLint values[4]{};
    Unpack() {
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        for (int k = 0; k < 4; ++k) {
            values[k] = integer(keys[k]);
            glPixelStorei(keys[k], k ? 0 : 1);
        }
    }
    ~Unpack() {
        for (int k = 0; k < 4; ++k) glPixelStorei(keys[k], values[k]);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, previous);
    }
};

GLuint compile(GLenum type, const std::string& text) {
    const GLuint shader = glCreateShader(type);
    const char* source = text.c_str();
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint compiled{};
    glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (!compiled) {
        char log[4096]{};
        glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
        glDeleteShader(shader);
        throw std::runtime_error(std::string("Object shader failed: ") + log);
    }
    return shader;
}

GLuint link() {
    const std::string header = std::string("#version 450 core\n") + object::shaders::blocks;
    const GLuint vertex = compile(GL_VERTEX_SHADER, header + object::shaders::vertex);
    GLuint fragment = 0;
    try {
        fragment = compile(GL_FRAGMENT_SHADER, header + object::shaders::fragment);
    } catch (...) {
        glDeleteShader(vertex);
        throw;
    }
    const GLuint program = glCreateProgram();
    glAttachShader(program, vertex);
    glAttachShader(program, fragment);
    glLinkProgram(program);
    glDeleteShader(vertex);
    glDeleteShader(fragment);
    GLint linked{};
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[4096]{};
        glGetProgramInfoLog(program, sizeof(log), nullptr, log);
        glDeleteProgram(program);
        throw std::runtime_error(std::string("Object program failed: ") + log);
    }
    return program;
}

struct GpuVertex {
    float position[3], normal[3];
    std::uint8_t color0[4], color1[4];
    float uv[8][2];
    std::int32_t slot;
};

GpuVertex convert(const object::Vertex& v) {
    GpuVertex g{};
    std::copy(v.position.begin(), v.position.end(), g.position);
    std::copy(v.normal.begin(), v.normal.end(), g.normal);
    std::copy(v.color0.begin(), v.color0.end(), g.color0);
    std::copy(v.color1.begin(), v.color1.end(), g.color1);
    for (unsigned i = 0; i < 8; ++i) std::copy(v.uv[i].begin(), v.uv[i].end(), g.uv[i]);
    g.slot = std::int32_t(v.matrix);
    return g;
}

constexpr GLenum compareFunction[] = {GL_NEVER,   GL_LESS,     GL_EQUAL,  GL_LEQUAL,
                                      GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS};
GLenum sourceFactor(unsigned f) {
    constexpr GLenum table[] = {GL_ZERO,      GL_ONE,           GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR,
                                GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA};
    return table[f & 7];
}
GLenum destinationFactor(unsigned f) {
    constexpr GLenum table[] = {GL_ZERO,      GL_ONE,           GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR,
                                GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA};
    return table[f & 7];
}

// One object archive member on the GPU: its main model, textures and draws.
struct Prototype {
    object::Resource resource;
    object::Model model;  // Animated copy.
    object::Animator animator;
    bool morph{};
    // Drawn between the sky and the course in the original, so the course
    // covers it. Drawn after the course here, so depth tests stand in for order.
    bool background{};
    float rate = 1, offset = 0;  // Animation frame per scene frame.
    std::map<std::string, GLuint> images;
    struct Batch {
        unsigned draw, material;
        GLint first;
        GLsizei count;
        ObjectPass pass;
    };
    std::vector<Batch> batches;
    unsigned passes{};  // Every batch's pass
    std::vector<MaterialBlock> blocks;  // Static material registers.
    std::vector<std::array<GLuint, 8>> samplers;
    GLuint vertices{}, buffer{};
    float morphFrame = -1;

    Prototype(const Bytes& brres, const std::string& name, const std::vector<Light>& lights)
        : resource(object::loadResource(brres, name)) {
        const auto found = resource.models.size() == 1 ? resource.models.begin() : resource.models.end();
        require(found != resource.models.end(), "no single model for the object");
        model = found->second;
        animator = object::Animator(resource, model, name);
        require(model.matrices.size() <= maximumMatrices, "too many object matrices");
        for (const auto& material : model.materials) blocks.push_back(registers(material, lights));
        morph = animator.morphs();
    }

    ~Prototype() {
        for (auto& set : samplers) glDeleteSamplers(GLsizei(set.size()), set.data());
        for (auto& [key, image] : images) glDeleteTextures(1, &image);
        glDeleteVertexArrays(1, &vertices);
        glDeleteBuffers(1, &buffer);
    }

    MaterialBlock registers(const object::Material& m, const std::vector<Light>& lights) {
        MaterialBlock b{};
        const auto& bp = m.bp;
        b.counts[0] = std::int32_t(m.channels);
        b.counts[1] = std::int32_t(m.texgens);
        b.counts[2] = std::int32_t(m.stages);
        b.counts[3] = std::int32_t(m.indirect);
        const Light* set = m.lightSet >= 0 && unsigned(m.lightSet) < lights.size() ? &lights[m.lightSet] : nullptr;
        for (unsigned c = 0; c < 2; ++c) {
            const auto& ch = m.channel[c];
            // A light set enables its light and scales the channel's ambient color.
            const std::uint32_t mask = set ? 1u << (2 + m.lightSet % 4) : 0;
            b.control[c][0] = std::int32_t(ch.color | mask);
            b.control[c][1] = std::int32_t(ch.alpha | mask);
            for (unsigned i = 0; i < 4; ++i) {
                b.materialColor[c][i] = ch.material[i] / 255.f;
                unsigned ambient = ch.ambient[i];
                if (set && i < 3) ambient = (ambient * set->ambient[i] + 127) / 255;
                b.ambientColor[c][i] = ambient / 255.f;
            }
        }
        for (unsigned t = 0; t < 8; ++t) {
            b.texgen[t][0] = std::int32_t(m.texgen[t]);
            b.texgen[t][1] = std::int32_t(m.postgen[t]);
            for (unsigned r = 0; r < 3; ++r) b.texMatrix[3 * t + r][r] = 1;
        }
        b.compare[0] = std::int32_t(bp[0xf3]);
        for (unsigned s = 0; s < 16; ++s) {
            const auto order = bp[0x28 + s / 2] >> (s % 2 ? 12 : 0);
            const auto ksel = bp[0xf6 + s / 2] >> (s % 2 ? 10 : 0);
            b.stage[s][0] = std::int32_t(bp[0xc0 + 2 * s]);
            b.stage[s][1] = std::int32_t(bp[0xc1 + 2 * s]);
            b.stage[s][2] = std::int32_t(bits(order, 0, 3) | bits(order, 3, 3) << 3 | bits(order, 6, 1) << 6 |
                                         bits(order, 7, 3) << 7);
            b.stage[s][3] = std::int32_t(bits(ksel, 4, 5) | bits(ksel, 9, 5) << 5);
            b.stageIndirect[s][0] = std::int32_t(bp[0x10 + s]);
        }
        for (unsigned t = 0; t < 4; ++t) {
            const auto rg = bp[0xf6 + 2 * t], ba = bp[0xf7 + 2 * t];
            b.swaps[t][0] = std::int32_t(bits(rg, 0, 2));
            b.swaps[t][1] = std::int32_t(bits(rg, 2, 2));
            b.swaps[t][2] = std::int32_t(bits(ba, 0, 2));
            b.swaps[t][3] = std::int32_t(bits(ba, 2, 2));
        }
        for (unsigned i = 0; i < 4; ++i) {
            const auto ra = m.color[2 * i], bg = m.color[2 * i + 1];
            b.registers[i][0] = signed11(bits(ra, 0, 11));
            b.registers[i][1] = signed11(bits(bg, 12, 11));
            b.registers[i][2] = signed11(bits(bg, 0, 11));
            b.registers[i][3] = signed11(bits(ra, 12, 11));
            const auto kra = m.konst[2 * i], kbg = m.konst[2 * i + 1];
            b.konst[i][0] = std::int32_t(bits(kra, 0, 8));
            b.konst[i][1] = std::int32_t(bits(kbg, 12, 8));
            b.konst[i][2] = std::int32_t(bits(kbg, 0, 8));
            b.konst[i][3] = std::int32_t(bits(kra, 12, 8));
        }
        for (unsigned i = 0; i < 4; ++i) {
            const auto scales = bp[i < 2 ? 0x25 : 0x26] >> (8 * (i % 2));
            b.indirect[i][0] = std::int32_t(bits(bp[0x27], 6 * i, 3));
            b.indirect[i][1] = std::int32_t(bits(bp[0x27], 6 * i + 3, 3));
            b.indirect[i][2] = std::int32_t(bits(scales, 0, 4));
            b.indirect[i][3] = std::int32_t(bits(scales, 4, 4));
        }
        for (unsigned k = 0; k < 3; ++k) {
            const std::uint32_t column[3] = {bp[0x06 + 3 * k], bp[0x07 + 3 * k], bp[0x08 + 3 * k]};
            const int scale = int(bits(column[0], 22, 2) | bits(column[1], 22, 2) << 2 | bits(column[2], 22, 2) << 4);
            for (unsigned c = 0; c < 3; ++c) {
                b.indirectMatrix[2 * k][c] = float(signed11(bits(column[c], 0, 11))) / 1024.f;
                b.indirectMatrix[2 * k + 1][c] = float(signed11(bits(column[c], 11, 11))) / 1024.f;
            }
            b.indirectMatrix[2 * k][3] = std::ldexp(1.f, scale - 17);
        }
        // Texture coordinates take the size of the map that a stage samples with them.
        auto scaleFor = [&](unsigned coordinate, unsigned map) {
            if (map >= m.samplers.size() || !resource.textures.contains(m.samplers[map].texture)) return;
            const auto& level = resource.textures.at(m.samplers[map].texture).images.front();
            b.coordinateScale[coordinate][0] = float(level.width);
            b.coordinateScale[coordinate][1] = float(level.height);
        };
        for (unsigned i = 0; i < m.indirect; ++i) scaleFor(unsigned(b.indirect[i][1]), unsigned(b.indirect[i][0]));
        for (unsigned s = m.stages; s-- > 0;)
            if (b.stage[s][2] & 64) scaleFor(unsigned(b.stage[s][2] >> 3) & 7, unsigned(b.stage[s][2]) & 7);
        for (unsigned i = 0; i < m.samplers.size() && m.problem.empty(); ++i) {
            const auto& level = resource.textures.at(m.samplers[i].texture).images.front();
            b.texinfo[i][0] = level.width;
            b.texinfo[i][1] = level.height;
        }
        return b;
    }

    void upload() {
        const Unpack unpack;
        for (const auto& [name, levels] : resource.textures) {
            auto& id = images[name];
            glCreateTextures(GL_TEXTURE_2D, 1, &id);
            const auto& base = levels.images.front();
            glTextureStorage2D(id, GLsizei(levels.images.size()), GL_RGBA8, base.width, base.height);
            for (unsigned level = 0; level < levels.images.size(); ++level) {
                const auto& t = levels.images[level];
                glTextureSubImage2D(id, GLint(level), 0, 0, t.width, t.height, GL_RGBA, GL_UNSIGNED_BYTE,
                                    t.rgba.data());
            }
        }
        constexpr GLenum wrap[] = {GL_CLAMP_TO_EDGE, GL_REPEAT, GL_MIRRORED_REPEAT};
        constexpr GLenum filter[] = {GL_NEAREST, GL_LINEAR, GL_NEAREST_MIPMAP_NEAREST, GL_LINEAR_MIPMAP_NEAREST,
                                     GL_NEAREST_MIPMAP_LINEAR, GL_LINEAR_MIPMAP_LINEAR};
        for (const auto& material : model.materials) {
            auto& set = samplers.emplace_back();
            for (unsigned i = 0; i < material.samplers.size() && material.problem.empty(); ++i) {
                const auto& s = material.samplers[i];
                auto& id = set[i];
                glCreateSamplers(1, &id);
                glSamplerParameteri(id, GL_TEXTURE_WRAP_S, wrap[s.wrapS]);
                glSamplerParameteri(id, GL_TEXTURE_WRAP_T, wrap[s.wrapT]);
                glSamplerParameteri(id, GL_TEXTURE_MAG_FILTER, filter[s.magFilter]);
                glSamplerParameteri(id, GL_TEXTURE_MIN_FILTER, filter[s.minFilter]);
                glSamplerParameterf(id, GL_TEXTURE_LOD_BIAS, std::trunc(std::clamp(s.bias, -4.f, 3.99f) * 32.f) / 32.f);
                const auto& levels = resource.textures.at(s.texture);
                glSamplerParameterf(id, GL_TEXTURE_MIN_LOD, levels.minLod);
                glSamplerParameterf(id, GL_TEXTURE_MAX_LOD, levels.maxLod);
            }
        }
        std::vector<GpuVertex> data;
        for (unsigned d = 0; d < model.draws.size(); ++d) {
            const auto& draw = model.draws[d];
            const auto& bp = model.materials[draw.material].bp;
            const auto pass = objectPass(draw.translucent, bp[0x40], bp[0x41]);
            batches.push_back({d, draw.material, GLint(data.size()), GLsizei(draw.triangles.size()), pass});
            passes |= pass;
            for (const auto& v : draw.triangles) data.push_back(convert(v));
        }
        glCreateVertexArrays(1, &vertices);
        glCreateBuffers(1, &buffer);
        glNamedBufferStorage(buffer, GLsizeiptr(std::max<std::size_t>(1, data.size()) * sizeof(GpuVertex)),
                             data.empty() ? nullptr : data.data(), morph ? GL_DYNAMIC_STORAGE_BIT : 0);
        glVertexArrayVertexBuffer(vertices, 0, buffer, 0, sizeof(GpuVertex));
        auto attribute = [&](unsigned index, int count, GLenum type, bool normalized, std::size_t offset) {
            glEnableVertexArrayAttrib(vertices, index);
            glVertexArrayAttribBinding(vertices, index, 0);
            glVertexArrayAttribFormat(vertices, index, count, type, normalized, GLuint(offset));
        };
        attribute(0, 3, GL_FLOAT, false, offsetof(GpuVertex, position));
        attribute(1, 3, GL_FLOAT, false, offsetof(GpuVertex, normal));
        attribute(2, 4, GL_UNSIGNED_BYTE, true, offsetof(GpuVertex, color0));
        attribute(3, 4, GL_UNSIGNED_BYTE, true, offsetof(GpuVertex, color1));
        for (unsigned i = 0; i < 8; ++i) attribute(4 + i, 2, GL_FLOAT, false, offsetof(GpuVertex, uv) + 8 * i);
        glEnableVertexArrayAttrib(vertices, 12);
        glVertexArrayAttribBinding(vertices, 12, 0);
        glVertexArrayAttribIFormat(vertices, 12, 1, GL_INT, offsetof(GpuVertex, slot));
    }

    // Animated state at an object frame, shared by every instance at that frame.
    void animate(float frame) {
        if (animator.empty()) return;
        animator.apply(model, frame);
        if (!morph || frame == morphFrame) return;
        morphFrame = frame;
        std::vector<GpuVertex> data;
        for (const auto& draw : model.draws)
            for (const auto& v : draw.triangles) data.push_back(convert(v));
        glNamedBufferSubData(buffer, 0, GLsizeiptr(data.size() * sizeof(GpuVertex)), data.data());
    }
};

enum class Behavior { fixed, itembox, airship, bridge, platform, floor, mover, piece };

// The airship rides its route at the speed of each point, easing its heading.
// Cyclic routes loop; others run back and forth.
struct Airship {
    std::vector<Vec3> points;
    std::vector<float> speeds;
    struct State {
        Vec3 position, direction;
    };
    std::vector<State> states;  // From the first scene frame.
    unsigned segment{};
    float travelled{};
    Vec3 heading{};

    static constexpr unsigned lead = 132;  // Route frames before the first scene frame.

    Airship(const ObjectRoute& route, float defaultSpeed) {
        require(route.points.size() >= 2, "short object route");
        for (const auto& p : route.points) {
            points.push_back(p.position);
            speeds.push_back(p.setting1 ? float(p.setting1) : defaultSpeed);
        }
        if (!route.cyclic) {
            // Unfold the return journey so every route is a loop.
            for (auto i = route.points.size() - 1; i-- > 1;) {
                points.push_back(points[i]);
                speeds.push_back(speeds[i]);
            }
        }
        heading = target();
        for (unsigned i = 0; i < lead; ++i) step();
        states.push_back({position(), heading});
    }

    unsigned next(unsigned i) const { return (i + 1) % unsigned(points.size()); }
    float span(unsigned i) const { return length(points[next(i)] - points[i]); }
    Vec3 position() const {
        const float s = span(segment);
        return s > 0 ? points[segment] + (points[next(segment)] - points[segment]) * (travelled / s) : points[segment];
    }
    Vec3 target() const { return normalized(points[next(segment)] - points[segment]); }

    void step() {
        const float s = span(segment);
        travelled += std::lerp(speeds[segment], speeds[next(segment)], s > 0 ? travelled / s : 0);
        // Bounded, so that a route of coincident points cannot stall.
        for (std::size_t n = 0; n < points.size() && travelled >= span(segment); ++n) {
            travelled -= span(segment);
            segment = next(segment);
        }
        Vec3 goal = target();
        if (std::abs(goal.y) > .1f) goal.y = .01f;
        heading = heading + (goal - heading) * .01f;
        const float n = length(heading);
        heading = n * n > 1.1920929e-7f ? heading / n : Vec3{0, 0, 1};
    }

    const State& at(unsigned tick) {
        while (states.size() <= tick) {
            step();
            states.push_back({position(), heading});
        }
        return states[tick];
    }
};

struct Instance {
    Prototype* prototype{};
    Behavior behavior{};
    Matrix world = identity();
    unsigned index{};  // Creation order among the course objects.
    std::size_t row{};  // Course route object, for its enable.cobj presence
    int box{-1};       // Index in ItemFrame::boxes
    std::unique_ptr<Airship> airship;
    // A tilting bridge: its place among the course's bridges and its route placement.
    unsigned bridge{};
    Vec3 position{}, rotation{}, scale{1, 1, 1};
    // A moving drivable object follows the same motion as its collision. The twisted road's
    // joints 3 to 20 are bone indices, or -1 when the model lacks one.
    std::optional<course::Platform> platform;
    std::array<int, course::Platform::twistedJoints> joints{};
    // A flexible floor: its object ID, the bones its pose moves in order, and the rope bridge's
    // root, which the object narrows.
    std::uint16_t floor{};
    std::vector<unsigned> floorJoints;
    int floorRoot{-1};
    // A moving object, or an escalator group's two flights, drawn where its collision stands.
    std::vector<course::MovingObject> movers;
    // A falling piece, drawn where it stands on the frame's clock, and the renderer's own copy of
    // its rotation drift.
    std::optional<course::FallingPiece> piece;
    std::optional<course::PieceRotation> pieceRotation;
};

Vec3 vec(course::Position3 p) { return {p[0], p[1], p[2]}; }
course::Position3 point(Vec3 v) { return {v.x, v.y, v.z}; }

Matrix facing(Vec3 position, Vec3 forward) {
    const Vec3 z = normalized(forward);
    Vec3 x = normalized(cross(Vec3{0, 1, 0}, z));
    if (length(x) == 0) x = {1, 0, 0};
    const Vec3 y = cross(z, x);
    return {x.x, y.x, z.x, position.x, x.y, y.y, z.y, position.y, x.z, y.z, z.z, position.z};
}

// World matrices of a skeleton from bone local matrices.
std::vector<Matrix> boneWorlds(const object::Model& model, const Matrix& world, const std::vector<Matrix>& locals) {
    std::vector<Matrix> bones(model.bones.size());
    for (unsigned i = 0; i < model.bones.size(); ++i) {
        const int parent = model.bones[i].parent;
        bones[i] = object::multiply(parent < 0 ? world : bones[parent], locals[i]);
    }
    return bones;
}

std::vector<Matrix> boneLocals(const object::Model& model) {
    std::vector<Matrix> locals;
    for (const auto& bone : model.bones) locals.push_back(object::localMatrix(bone));
    return locals;
}

struct Quaternion {
    float w, x, y, z;
};

Quaternion rotationOf(const object::Bone& bone) {
    object::Bone unit;
    unit.rotation = bone.rotation;
    const Matrix m = object::localMatrix(unit);
    const float trace = m[0] + m[5] + m[10];
    Quaternion q;
    if (trace > 0) {
        const float s = std::sqrt(trace + 1) * 2;
        q = {s / 4, (m[9] - m[6]) / s, (m[2] - m[8]) / s, (m[4] - m[1]) / s};
    } else if (m[0] > m[5] && m[0] > m[10]) {
        const float s = std::sqrt(1 + m[0] - m[5] - m[10]) * 2;
        q = {(m[9] - m[6]) / s, s / 4, (m[1] + m[4]) / s, (m[2] + m[8]) / s};
    } else if (m[5] > m[10]) {
        const float s = std::sqrt(1 + m[5] - m[0] - m[10]) * 2;
        q = {(m[2] - m[8]) / s, (m[1] + m[4]) / s, s / 4, (m[6] + m[9]) / s};
    } else {
        const float s = std::sqrt(1 + m[10] - m[0] - m[5]) * 2;
        q = {(m[4] - m[1]) / s, (m[2] + m[8]) / s, (m[6] + m[9]) / s, s / 4};
    }
    return q;
}

// A bone between two animated poses: scale and translation blend linearly,
// rotation by the normalized quaternion blend.
Matrix blendBone(const object::Bone& a, const object::Bone& b, float t) {
    const Quaternion p = rotationOf(a);
    Quaternion q = rotationOf(b);
    if (p.w * q.w + p.x * q.x + p.y * q.y + p.z * q.z < 0) q = {-q.w, -q.x, -q.y, -q.z};
    Quaternion r{std::lerp(p.w, q.w, t), std::lerp(p.x, q.x, t), std::lerp(p.y, q.y, t), std::lerp(p.z, q.z, t)};
    const float n = std::sqrt(r.w * r.w + r.x * r.x + r.y * r.y + r.z * r.z);
    r = {r.w / n, r.x / n, r.y / n, r.z / n};
    const float rotation[9] = {1 - 2 * (r.y * r.y + r.z * r.z), 2 * (r.x * r.y - r.w * r.z), 2 * (r.x * r.z + r.w * r.y),
                               2 * (r.x * r.y + r.w * r.z), 1 - 2 * (r.x * r.x + r.z * r.z), 2 * (r.y * r.z - r.w * r.x),
                               2 * (r.x * r.z - r.w * r.y), 2 * (r.y * r.z + r.w * r.x), 1 - 2 * (r.x * r.x + r.y * r.y)};
    Matrix m{};
    for (unsigned i = 0; i < 3; ++i) {
        for (unsigned j = 0; j < 3; ++j) m[4 * i + j] = rotation[3 * i + j] * std::lerp(a.scale[j], b.scale[j], t);
        m[4 * i + 3] = std::lerp(a.translation[i], b.translation[i], t);
    }
    return m;
}

// Unit columns, for an attachment that ignores its parent bone's scale.
Matrix withoutScale(Matrix m) {
    for (unsigned c = 0; c < 3; ++c) {
        const float n = length3(m[c], m[4 + c], m[8 + c]);
        if (n == 0) continue;
        for (unsigned r = 0; r < 3; ++r) m[4 * r + c] /= n;
    }
    return m;
}

int boneIndex(const object::Model& model, std::string_view name) {
    for (unsigned i = 0; i < model.bones.size(); ++i)
        if (model.bones[i].name == name) return int(i);
    return -1;
}

// The bones a flexible floor's object finds by name when it is created (0x80805AD8,
// 0x80807F40 and 0x807FABC4), in the order of its pose, and for the rope bridge its root.
// False if the model lacks one, which the game treats as fatal.
bool findFloorJoints(Instance& instance, const object::Model& model) {
    using course::AnalyticFloors;
    const bool bridge = instance.floor == AnalyticFloors::bridgeId;
    const std::string prefix = bridge ? "joint0" : "joint";
    const unsigned first = bridge ? 2 : instance.floor == AnalyticFloors::netId ? 1 : 3;
    std::vector<unsigned> joints;
    for (unsigned k = 0; k < AnalyticFloors::jointCount(instance.floor); ++k) {
        const int bone = boneIndex(model, prefix + std::to_string(first + k));
        if (bone < 0) return false;
        joints.push_back(unsigned(bone));
    }
    const int root = bridge ? boneIndex(model, "DKturibashiGC") : -1;
    if (bridge && root < 0) return false;
    instance.floorJoints = std::move(joints);
    instance.floorRoot = root;
    return true;
}

// The starting official: body and hair, the rod held at the body's rod
// bone and the countdown lamps hanging from the rod's hook (common archive
// models, attached as the countdown actor attaches them). Its drop shadow is not drawn.
struct StartingSignal {
    std::unique_ptr<Prototype> body, hair, rod, lamps;
    object::Model bodyBlend, rodBlend;  // Poses of the countdown clip while it blends in.
    object::Animator bodyWave, bodyCount, rodWave, rodCount;
    std::array<object::Animator, 4> lampClips;
    int head{-1}, holder{-1}, hook{-1};
    signal::Motion motion;

    StartingSignal(const course::CourseAssets& assets, const std::vector<Light>& lights) {
        auto load = [&](const char* file, const char* model) {
            const auto* brres = assets.find(file);
            require(brres, "missing starting signal resource");
            return std::make_unique<Prototype>(*brres, model, lights);
        };
        body = load("jugemu.brres", "jugemu");
        hair = load("jugemu.brres", "jugemu_hair");
        rod = load("rod.brres", "rod");
        lamps = load("jugemu_signal.brres", "jugemu_signal");
        bodyWave = object::Animator(body->resource, body->model, "jg_ww");
        bodyCount = object::Animator(body->resource, body->model, "jg_cd");
        rodWave = object::Animator(rod->resource, rod->model, "jg_ww");
        rodCount = object::Animator(rod->resource, rod->model, "jg_cd");
        constexpr const char* lampNames[] = {"hg_signal_light1", "hg_signal_light2", "hg_signal_light3",
                                             "hg_signal_start"};
        for (unsigned k = 0; k < lampClips.size(); ++k)
            lampClips[k] = object::Animator(lamps->resource, lamps->model, lampNames[k]);
        require(!bodyWave.empty() && !bodyCount.empty() && !rodWave.empty() && !rodCount.empty() &&
                    std::none_of(lampClips.begin(), lampClips.end(), [](const auto& a) { return a.empty(); }),
                "missing starting signal clip");
        bodyBlend = body->model;
        rodBlend = rod->model;
        head = boneIndex(body->model, "ef_head");
        holder = boneIndex(body->model, "CON_ROD");
        hook = boneIndex(rod->model, "ef_hook");
        require(head >= 0 && holder >= 0 && hook >= 0, "missing starting signal bone");
    }

    void upload() {
        for (auto* part : {body.get(), hair.get(), rod.get(), lamps.get()}) part->upload();
    }

    // Local bone matrices at the shown clip state, blending the countdown clip in.
    static std::vector<Matrix> pose(Prototype& part, object::Model& blend, const object::Animator& wave,
                                    const object::Animator& count, const signal::Clips& clips) {
        wave.apply(part.model, clips.waveFrame);
        if (clips.countdownWeight <= 0) return boneLocals(part.model);
        count.apply(blend, std::min(clips.countdownFrame, count.duration()));
        if (clips.countdownWeight >= 1) return boneLocals(blend);
        std::vector<Matrix> locals;
        for (unsigned i = 0; i < part.model.bones.size(); ++i)
            locals.push_back(blendBone(part.model.bones[i], blend.bones[i], clips.countdownWeight));
        return locals;
    }

    struct Part {
        Prototype* prototype;
        Matrix world;
        std::vector<Matrix> bones;
    };

    // The parts to draw for a displayed frame, or none outside the countdown.
    std::vector<Part> parts(const RaceFrame& frame, const std::vector<Light>& lights) {
        if (frame.status.phase == Phase::flyover) return {};
        const unsigned tick = frame.status.gridTick;
        const auto now = motion.at(tick);
        if (!now || !now->visible) return {};
        Matrix world = now->world;
        float shown = float(tick);
        if (frame.fraction > 0) {
            if (const auto next = motion.at(tick + 1); next && next->visible) {
                for (unsigned k = 0; k < world.size(); ++k) world[k] = std::lerp(world[k], next->world[k], frame.fraction);
                shown += frame.fraction;
            }
        }
        const auto clips = signal::clips(shown);
        std::vector<Part> result;
        auto bodyBones = boneWorlds(body->model, world, pose(*body, bodyBlend, bodyWave, bodyCount, clips));
        const Matrix rodWorld = withoutScale(bodyBones[std::size_t(holder)]);
        auto rodBones = boneWorlds(rod->model, rodWorld, pose(*rod, rodBlend, rodWave, rodCount, clips));
        const Matrix headWorld = bodyBones[std::size_t(head)], lampWorld = rodBones[std::size_t(hook)];
        lampClips[clips.lamp].apply(lamps->model, clips.lampFrame);
        for (unsigned i = 0; i < lamps->model.materials.size(); ++i)
            lamps->blocks[i] = lamps->registers(lamps->model.materials[i], lights);
        result.push_back({body.get(), world, std::move(bodyBones)});
        result.push_back({hair.get(), headWorld, boneWorlds(hair->model, headWorld, boneLocals(hair->model))});
        result.push_back({rod.get(), rodWorld, std::move(rodBones)});
        result.push_back({lamps.get(), lampWorld, boneWorlds(lamps->model, lampWorld, boneLocals(lamps->model))});
        return result;
    }
};

}  // namespace

// Item object models from Race/Common.szs, by ItemObj kind, and their base scale (ItemObj
// properties +0x44). The bullet rider and the blast (item_presentation.hpp) have their own models.
struct ItemModel {
    const char* file;
    const char* model;
    float scale;
};
constexpr std::array<ItemModel, objectKinds> itemModels{{
    {"koura_green.brres", "koura_green", 1},      {"koura_red.brres", "koura_red", 1},
    {"banana.brres", "banana", 1.15f},            {"kinoko.brres", "kinoko", 1},
    {"star.brres", "star", 1},                    {"togezo_koura.brres", "togezo_koura", 1},
    {"thunder.brres", "thunder", 1},              {"itemBoxNiseRtpa.brres", "itemBoxNise", 1},
    {"big_kinoko.brres", "big_kinoko", 1},        {"bomb.brres", "bomb", 1.3f},
    {"gesso.brres", "gesso", .4f},                {"pow_bloc.brres", "pow_bloc", 1},
    {"kinoko_p.brres", "kinoko_p", 1},            {"kart_killer.brres", "kart_killer", 1},
    {"kumo.brres", "kumo", 1.3f},
}};

struct ObjectRenderer::Impl {
    std::vector<Light> lights;
    std::array<std::unique_ptr<Prototype>, objectKinds> itemPrototypes;
    std::unique_ptr<Prototype> blastPrototype;
    // The blast model's own bones and materials, which every blast's clips start from, its color
    // clips by name and the end of its bone clip.
    struct Burst {
        std::vector<object::Bone> bones;
        std::vector<object::Material> materials;
        std::map<std::string, object::Animator> colors;
        float end = burstEnd;
    } burst;
    // Battles: the course's coin model where coins are in play, and the balloons on the karts.
    Prototype* coinPrototype{};
    std::unique_ptr<Prototype> balloonPrototype, blueBalloonPrototype;
    std::map<std::string, std::unique_ptr<Prototype>> prototypes;
    // Each traffic placement's model, keyed by route row.
    std::map<std::uint16_t, Prototype*> traffic;
    std::vector<Instance> instances;
    std::set<std::string> rejected;
    std::vector<std::string> notes;
    std::unique_ptr<StartingSignal> signal;
    GLuint program{}, sceneBuffer{}, poseBuffer{}, materialBuffer{};

    Impl(const course::CourseAssets& assets, const Selection& selection, bool retro) {
        const Battle battle = selection.battle;
        try {
            lights = readLights(assets);
        } catch (const std::exception& e) {
            // Lit materials then use their own channel colors.
            notes.push_back(std::string("light set: ") + e.what());
        }
        const auto* flow = assets.find("ObjFlow.bin");
        require(flow, "missing object table");
        const auto names = objectNames(*flow);
        const auto resources = objectNames(*flow, 0x20);
        const auto route = readRoute(assets.kmp());
        // What a timed object reads from RaceConfig, as the course physics gets it.
        const course::RaceSettings settings{engineClass(selection, retro, route.stage.speedFactor).engine,
                                            assets.courseId};
        // Each item box object draws its boxes at their places in the race items' order.
        std::vector<std::pair<int, unsigned>> boxRows(route.objects.size(), {-1, 0});
        const auto slots = itemBoxSlots(route);
        for (unsigned i = 0; i < slots.size(); ++i) {
            auto& [first, count] = boxRows[slots[i].row];
            if (first < 0) first = int(i);
            ++count;
        }
        unsigned created = 0, bridges = 0;
        for (std::size_t row = 0; row < route.objects.size(); ++row) {
            const auto& object = route.objects[row];
            const auto [box, boxCount] = boxRows[row];
            // Bridges are numbered as the course physics loads them.
            const bool bridge = object.id == course::BridgeCollision::objectId && (object.presence & 1);
            const unsigned bridgeIndex = bridge ? bridges++ : 0;
            const bool analytic = course::AnalyticFloors::covers(object.id);
            const bool flexible = analytic && course::AnalyticFloors::posed(object.id);
            const bool moving = course::MovingObject::covers(object.id);
            const auto movingModel = course::MovingObject::modelFile(object.id);
            const auto name = names.find(object.id);
            if (name == names.end() || !modelled(name->second)) continue;
            const unsigned index = created++;
            if (!(object.presence & 1)) continue;
            // Traffic is drawn where the race moves it, never at its placement. Time Trials have
            // no bomb cars.
            if (Traffic::covers(object.id)) {
                if (object.id != Traffic::bombId || selection.trial == Trial::none)
                    loadTraffic(assets, route, row, resources.at(object.id), retro);
                continue;
            }
            // Coin placements (115) are only where Coin Runners puts its coins; the round draws them.
            const bool coin = object.id == 115 && battle != Battle::none;
            if (coin && battle != Battle::coin) continue;
            // Some class names differ from their resource files, as TownBridgeDSc and DKturibashiGCc do.
            // An escalator group draws its two flights with the escalator model, and every item box
            // kind the box model. A Retro placement first looks for its own indexed file (803D2320)
            // but keeps the plain model name inside it.
            const std::string stem = box >= 0               ? "itembox"
                                     : bridge || analytic   ? resources.at(object.id)
                                     : !movingModel.empty() ? movingModel
                                                            : name->second;
            const auto file = retro ? course::indexedResource(route, row, stem, ".brres", assets.members) : stem;
            const auto* brres = assets.find(file + ".brres");
            if (!brres) continue;
            // A falling piece draws the model of its own number from the shared resource file.
            std::optional<course::FallingPiece> piece;
            if (object.id == course::FallingPiece::objectId)
                piece.emplace(point(object.position), point(object.rotation), point(object.scale), object.settings,
                              settings);
            const auto model = piece ? piece->name() : stem;
            const auto key = piece ? file + "/" + model : file;
            // An object whose resource cannot be drawn is left out on its own.
            auto& prototype = prototypes[key];
            if (!prototype && !rejected.contains(key)) {
                try {
                    prototype = std::make_unique<Prototype>(*brres, model, lights);
                    for (const auto& m : prototype->model.materials)
                        if (!m.problem.empty()) notes.push_back(file + " material " + m.name + ": " + m.problem);
                } catch (const std::exception& e) {
                    rejected.insert(key);
                    notes.push_back(key + ": " + e.what());
                }
            }
            if (!prototype) {
                prototypes.erase(key);
                continue;
            }
            if (coin) {
                coinPrototype = prototype.get();
                continue;
            }
            Instance instance;
            instance.prototype = prototype.get();
            instance.index = index;
            instance.row = row;
            instance.world = placement(object.position, object.rotation, object.scale);
            if (name->second == "sun") prototype->background = true;
            if (box >= 0) {
                // Box textures run at three quarters speed from before the first scene frame.
                prototype->rate = .75f;
                prototype->offset = 14;
                // Boxes float above their marker, raised further by the seventh setting, until
                // the race items place them. A launcher's boxes take the next spin phases.
                Vec3 at = object.position;
                at.y += 180.f + float(std::int16_t(object.settings[6]));
                for (unsigned child = 0; child < boxCount; ++child) {
                    Instance part;
                    part.prototype = prototype.get();
                    part.behavior = Behavior::itembox;
                    part.index = index + child;
                    part.row = row;
                    part.box = box + int(child);
                    part.world = placement(at, {}, {.9f, .9f, .9f});
                    instances.push_back(std::move(part));
                }
                continue;
            } else if (bridge) {
                instance.behavior = Behavior::bridge;
                instance.bridge = bridgeIndex;
                instance.position = object.position;
                instance.rotation = object.rotation;
                instance.scale = object.scale;
            } else if (flexible) {
                instance.floor = object.id;
                if (findFloorJoints(instance, prototype->model)) instance.behavior = Behavior::floor;
                else notes.push_back(file + ": missing joints of the moving floor");
            } else if (piece) {
                instance.behavior = Behavior::piece;
                instance.scale = object.scale;
                instance.piece = piece;
                instance.pieceRotation.emplace(piece->placement().radians);
            } else if (moving) {
                // An object that cannot move, as a flame pole without a largest scale, stays put.
                instance.rotation = object.rotation;
                instance.movers = course::MovingObject::make(object.id, point(object.position), point(object.rotation),
                                                             point(object.scale), object.settings);
                if (!instance.movers.empty()) instance.behavior = Behavior::mover;
            } else if (auto platform = course::Platform::make(object.id, point(object.position), point(object.rotation),
                                                              point(object.scale), object.settings)) {
                instance.behavior = Behavior::platform;
                instance.platform = platform;
                const auto& bones = prototype->model.bones;
                for (unsigned i = 0; i < instance.joints.size(); ++i) {
                    const auto joint = "joint" + std::to_string(course::Platform::firstTwistedJoint + i);
                    const auto found = std::find_if(bones.begin(), bones.end(),
                                                    [&](const object::Bone& b) { return b.name == joint; });
                    instance.joints[i] = found == bones.end() ? -1 : int(found - bones.begin());
                }
            } else if (name->second == "skyship" && object.route < route.objectRoutes.size()) {
                instance.behavior = Behavior::airship;
                instance.airship = std::make_unique<Airship>(route.objectRoutes[object.route], float(object.settings[0]));
            }
            instances.push_back(std::move(instance));
        }
        try {
            signal = std::make_unique<StartingSignal>(assets, lights);
        } catch (const std::exception& e) {
            notes.push_back(std::string("starting signal: ") + e.what());
        }
        // Time Trials only use mushrooms, so they load no item models.
        const auto loadItem = [&](const char* file, const char* model) -> std::unique_ptr<Prototype> {
            const auto* brres = assets.find(file);
            if (!brres) return notes.push_back(std::string(file) + ": missing"), nullptr;
            try {
                return std::make_unique<Prototype>(*brres, model, lights);
            } catch (const std::exception& e) {
                notes.push_back(std::string(file) + ": " + e.what());
                return nullptr;
            }
        };
        if (selection.trial == Trial::none) {
            const bool megaCloud = megaCloudLook(retro, selection.cloudType) && assets.find(megaCloudModelFile);
            for (unsigned k = 0; k < objectKinds; ++k) {
                // The Mega cloud keeps the regular model's name and scale.
                const bool mega = megaCloud && k == unsigned(ItemObject::cloud);
                itemPrototypes[k] = loadItem(mega ? megaCloudModelFile : itemModels[k].file, itemModels[k].model);
            }
            blastPrototype = loadItem("bombCore.brres", "bombCore");
            if (blastPrototype) {
                const auto& model = blastPrototype->model;
                burst.bones = model.bones;
                burst.materials = model.materials;
                if (!blastPrototype->animator.empty()) burst.end = blastPrototype->animator.duration();
                // Without its color clips a blast keeps the model's colors.
                try {
                    for (const char* name : burstColorClips)
                        burst.colors[name] = object::Animator(blastPrototype->resource, model, name);
                } catch (const std::exception& e) {
                    burst.colors.clear();
                    notes.push_back(std::string("bombCore.brres color clips: ") + e.what());
                }
            }
        }
        if (battle == Battle::balloon) {
            // Common.szs holds the red balloon (ballon) and the blue team's (ballon_b).
            balloonPrototype = loadItem("balloon.brres", "ballon");
            blueBalloonPrototype = loadItem("balloon.brres", "ballon_b");
        }
        program = link();
        for (auto& [name, prototype] : prototypes) prototype->upload();
        for (auto& prototype : itemPrototypes)
            if (prototype) prototype->upload();
        if (blastPrototype) blastPrototype->upload();
        if (balloonPrototype) balloonPrototype->upload();
        if (blueBalloonPrototype) blueBalloonPrototype->upload();
        if (signal) signal->upload();
        GLuint buffers[3];
        glCreateBuffers(3, buffers);
        sceneBuffer = buffers[0];
        poseBuffer = buffers[1];
        materialBuffer = buffers[2];
        glNamedBufferStorage(sceneBuffer, sizeof(SceneBlock), nullptr, GL_DYNAMIC_STORAGE_BIT);
        glNamedBufferStorage(poseBuffer, sizeof(PoseBlock), nullptr, GL_DYNAMIC_STORAGE_BIT);
        glNamedBufferStorage(materialBuffer, sizeof(MaterialBlock), nullptr, GL_DYNAMIC_STORAGE_BIT);
    }

    // A traffic placement's model (806D5EE4): by its appearance setting (TrafficView::variant), a
    // truck in blue, orange or green, a car in blue, red or yellow, or the bomb car. Other
    // appearances draw nothing. A Retro placement may have its own indexed file.
    void loadTraffic(const course::CourseAssets& assets, const CourseRoute& route, std::size_t row,
                     const std::string& resource, bool retro) {
        const auto& object = route.objects[row];
        const auto variant = std::int16_t(object.settings[3]);
        const bool bomb = object.id == Traffic::bombId;
        if (!bomb && (variant < 0 || variant > 2)) return;
        const std::string model = bomb                             ? resource
                                  : object.id == Traffic::truckId ? resource + '_' + "bog"[variant]
                                                                   : std::string("K_car_") + "bry"[variant];
        const auto file = retro ? course::indexedResource(route, row, resource, ".brres", assets.members) : resource;
        const auto* brres = assets.find(file + ".brres");
        if (!brres) return notes.push_back(file + ".brres: missing");
        const auto key = file + "/" + model;
        auto& prototype = prototypes[key];
        if (!prototype && !rejected.contains(key)) {
            try {
                prototype = std::make_unique<Prototype>(*brres, model, lights);
            } catch (const std::exception& e) {
                rejected.insert(key);
                notes.push_back(key + ": " + e.what());
            }
        }
        if (prototype)
            traffic[std::uint16_t(row)] = prototype.get();
        else
            prototypes.erase(key);
    }

    ~Impl() {
        const GLuint buffers[3] = {sceneBuffer, poseBuffer, materialBuffer};
        glDeleteBuffers(3, buffers);
        glDeleteProgram(program);
    }

    // World transform of an instance at a scene tick, blending neighbouring frames.
    Matrix worldAt(Instance& instance, float tick, const ItemBoxView& box) {
        if (instance.behavior == Behavior::itembox) {
            // Four shared spin phases advance 2 degrees per frame over a 181-step cycle.
            auto angle = [&](unsigned t) {
                return 2.f * float((45 * (instance.index % 4) + t + 180) % 181);
            };
            const auto whole = unsigned(tick);
            float a = angle(whole);
            const float b = angle(whole + 1);
            const float fraction = tick - float(whole);
            if (fraction > 0 && b != a) a += (b > a ? b - a : b + 360.f - a) * fraction;
            object::Bone spin;
            spin.translation = {box.center.x, box.center.y + box.lift, box.center.z};
            spin.rotation = {a, a, a};
            spin.scale = {box.scale, box.scale, box.scale};
            return object::localMatrix(spin);
        }
        if (instance.behavior == Behavior::airship) {
            const auto whole = unsigned(tick);
            const auto& s0 = instance.airship->at(whole);
            const auto& s1 = instance.airship->at(whole + 1);
            const float f = tick - float(whole);
            const Vec3 position = s0.position + (s1.position - s0.position) * f;
            const Vec3 direction = s0.direction + (s1.direction - s0.direction) * f;
            return facing(position, direction);
        }
        return instance.world;
    }

    struct Pending {
        Prototype* prototype;
        Matrix world;
        std::vector<Matrix> bones;
        float depth;
        // A blast's clip frame and color clip, which pose the shared model again just before it
        // draws, so that each blast keeps its own look in every pass.
        float burstFrame = -1;
        const object::Animator* burstColors{};
    };

    // A moving platform as its collision stood on this tick, blended toward the next tick's
    // clock in a subframe. Rocks and cranes translate; the twisted road replaces the rotation of
    // joints 3 to 20 with its twist about X (80813CFC).
    Pending platformPose(const Instance& instance, const RaceFrame& frame, const course::View& view) const {
        const auto& platform = *instance.platform;
        auto& model = instance.prototype->model;
        Matrix world;
        std::vector<Matrix> bones;
        if (platform.kind() == course::Platform::Kind::twistedWay) {
            world = instance.world;
            const auto a = platform.jointDegrees(frame.objectClock), b = platform.jointDegrees(frame.nextObjectClock);
            auto posed = model.bones;
            for (unsigned i = 0; i < instance.joints.size(); ++i)
                if (instance.joints[i] >= 0) posed[unsigned(instance.joints[i])].rotation = {std::lerp(a[i], b[i], frame.fraction), 0, 0};
            std::vector<Matrix> locals;
            for (const auto& bone : posed) locals.push_back(object::localMatrix(bone));
            bones = boneWorlds(model, world, locals);
        } else {
            const Vec3 a = vec(platform.position(frame.objectClock)), b = vec(platform.position(frame.nextObjectClock));
            world = placement(a + (b - a) * frame.fraction, vec(platform.rotationDegrees()), vec(platform.scale()));
        }
        return {instance.prototype, world, std::move(bones), object::multiply(view.view, world)[11]};
    }

    // A moving object as its collision stood on this tick, blended toward the next tick's clock in
    // a subframe.
    Pending moverPose(const Instance& instance, const course::MovingObject& mover, const RaceFrame& frame,
                      const course::View& view) const {
        const auto pose = mover.between(frame.objectClock, frame.nextObjectClock, frame.fraction);
        // Only the roulette turns its model; the others keep the route rotation.
        auto rotation = instance.rotation;
        if (mover.kind() == course::MovingObject::Kind::roulette)
            rotation.y += (pose.radians[1] - mover.pose(0).radians[1]) * (180 / std::numbers::pi_v<float>);
        const auto world = placement(vec(pose.position), rotation, vec(pose.size));
        return {instance.prototype, world, {}, object::multiply(view.view, world)[11]};
    }

    // A flexible floor as its object posed the joints on this tick, blended toward the next
    // tick's clock in a subframe. The rope bridge turns its joints; the net and the wave road
    // move theirs.
    Pending floorPose(const Instance& instance, const RaceFrame& frame, const course::View& view) const {
        using course::AnalyticFloors;
        const auto& model = instance.prototype->model;
        const auto a = AnalyticFloors::pose(instance.floor, frame.objectClock);
        const auto b = AnalyticFloors::pose(instance.floor, frame.nextObjectClock);
        auto posed = model.bones;
        // The rope bridge narrows its root once when it is created (0x80805AD8).
        if (instance.floorRoot >= 0) posed[unsigned(instance.floorRoot)].scale = {.8f, 1, 1};
        for (unsigned k = 0; k < instance.floorJoints.size(); ++k) {
            auto& bone = posed[instance.floorJoints[k]];
            object::Vector& target = instance.floor == AnalyticFloors::bridgeId ? bone.rotation : bone.translation;
            for (unsigned i = 0; i < 3; ++i) target[i] = std::lerp(a.joints[k][i], b.joints[k][i], frame.fraction);
        }
        std::vector<Matrix> locals;
        for (const auto& bone : posed) locals.push_back(object::localMatrix(bone));
        return {instance.prototype, instance.world, boneWorlds(model, instance.world, locals),
                object::multiply(view.view, instance.world)[11]};
    }

    // Coins on the field, and each kart's balloons in a row over its back, blue for the blue team.
    // Size and spacing are inferred from the observed frames; the original's balloon motion is not
    // ported.
    void battleObjects(const RaceFrame& frame, std::vector<Pending>& pending) const {
        const auto& view = frame.view;
        // The upright coin turns about its vertical axis above its placement (rate and height
        // inferred from the observed Coin Runners frames).
        constexpr float coinLift = 90, coinTurn = 4;
        const float yaw = std::remainder(coinTurn * std::max(0.f, frame.animationTick), 360.f);
        if (coinPrototype)
            for (const Vec3 at : frame.battle.coins) {
                const auto world = placement(at + Vec3{0, coinLift, 0}, {0, yaw, 0}, {1, 1, 1});
                pending.push_back({coinPrototype, world, {}, object::multiply(view.view, world)[11]});
            }
        if (!balloonPrototype) return;
        for (unsigned i = 0; i < frame.racerCount; ++i) {
            const auto& racer = frame.battle.racers[i];
            const unsigned count = racer.out ? 0 : std::min(racer.balloons, 5u);
            const auto& pose = frame.racers[i].pose;
            const Vec3 right{pose[0], pose[4], pose[8]}, up{pose[1], pose[5], pose[9]};
            const Vec3 forward{pose[2], pose[6], pose[10]};
            const Vec3 at{pose[3], pose[7], pose[11]};
            auto* model = racer.team == 2 && blueBalloonPrototype ? blueBalloonPrototype.get() : balloonPrototype.get();
            for (unsigned k = 0; k < count; ++k) {
                const float side = (float(k) - float(count - 1) * .5f) * 90.f;
                const float lift = 115.f + (k % 2 ? 0.f : 15.f);
                const Vec3 spot = at + right * side + up * lift - forward * 60.f;
                const float yaw = std::atan2(forward.x, forward.z) * (180.f / std::numbers::pi_v<float>);
                const auto world = placement(spot, {0, yaw, 0}, {5, 5, 5});
                pending.push_back({model, world, {}, object::multiply(view.view, world)[11]});
            }
        }
    }

    // Binds the program and the frame's scene block. The caller saves the GL state.
    void begin(const course::View& view) {
        glUseProgram(program);
        glBindBufferBase(GL_UNIFORM_BUFFER, 0, sceneBuffer);
        glBindBufferBase(GL_UNIFORM_BUFFER, 1, poseBuffer);
        glBindBufferBase(GL_UNIFORM_BUFFER, 2, materialBuffer);
        SceneBlock scene{};
        scene.projection[0] = view.projection[0];
        scene.projection[1] = view.projection[5];
        scene.projection[2] = view.projection[10];
        scene.projection[3] = view.projection[11];
        for (unsigned i = 0; i < std::min<std::size_t>(lights.size(), 4); ++i) {
            for (unsigned c = 0; c < 3; ++c) {
                scene.lightColor[i][c] = lights[i].color[c];
                scene.lightPosition[i][c] = lights[i].position[c];
            }
            scene.lightColor[i][3] = 1;
            scene.cosine[i][0] = scene.distance[i][0] = 1;
        }
        glNamedBufferSubData(sceneBuffer, 0, sizeof scene, &scene);
    }

    bool isItem(const Prototype* prototype) const {
        return prototype == blastPrototype.get() ||
               std::any_of(itemPrototypes.begin(), itemPrototypes.end(), [&](const auto& p) { return p.get() == prototype; });
    }

    // Poses the shared blast model for one blast. Bones, texture matrices and colors start again
    // from the model's own, so nothing of another blast stays.
    void poseBurst(float frame, const object::Animator* colors) {
        auto& prototype = *blastPrototype;
        auto& model = prototype.model;
        model.bones = burst.bones;
        model.materials = burst.materials;
        prototype.animator.apply(model, frame);
        if (colors) colors->apply(model, frame);
        for (unsigned i = 0; i < model.materials.size(); ++i)
            prototype.blocks[i] = prototype.registers(model.materials[i], lights);
    }

    void addBurst(const ItemObjectView& object, const course::View& view, std::vector<Pending>& pending) {
        if (!blastPrototype || !burstShown(object.age, burst.end)) return;
        const auto found = burst.colors.find(burstColorClip(object.kind == ItemObject::blueShell, object.team));
        const auto* colors = found == burst.colors.end() ? nullptr : &found->second;
        poseBurst(object.age, colors);
        const auto& model = blastPrototype->model;
        const auto world = placement(object.position, {}, {burstScale, burstScale, burstScale});
        Pending part{blastPrototype.get(), world, boneWorlds(model, world, boneLocals(model)),
                     object::multiply(view.view, world)[11]};
        part.burstFrame = object.age;
        part.burstColors = colors;
        pending.push_back(std::move(part));
    }

    // Item objects at their simulated, subframe blended positions, and the bullets that carry
    // their racers.
    void addItems(const RaceFrame& frame, std::vector<Pending>& pending) {
        const auto& view = frame.view;
        for (const auto& object : frame.items.objects) {
            if (object.blast) {
                addBurst(object, view, pending);
                continue;
            }
            auto* prototype = itemPrototypes[unsigned(object.kind)].get();
            if (!prototype) continue;
            const float scale = itemModels[unsigned(object.kind)].scale * object.scale;
            const auto world = placement(object.position, {0, object.yaw + object.spin, 0}, {scale, scale, scale});
            const auto eye = object::multiply(view.view, world);
            pending.push_back({prototype, world, {}, eye[11]});
        }
        if (auto* bullet = itemPrototypes[unsigned(ItemObject::bullet)].get())
            for (unsigned i = 0; i < frame.racerCount; ++i) {
                if (!frame.items.status[i].bullet) continue;
                Matrix world{};
                std::copy(frame.racers[i].pose.begin(), frame.racers[i].pose.end(), world.begin());
                const auto eye = object::multiply(view.view, world);
                pending.push_back({bullet, world, {}, eye[11]});
            }
    }

    void draw(const RaceFrame& frame) {
        const auto& view = frame.view;
        const float tick = std::max(0.f, frame.animationTick);
        const SavedState saved;
        begin(view);
        std::vector<Pending> pending;
        for (auto& [name, prototype] : prototypes) prototype->animate(prototype->rate * (tick + prototype->offset));
        for (auto& instance : instances) {
            // The frame's own enable.cobj state for the camera racer, never the physics.
            if (!frame.presence.drawn(instance.row)) continue;
            if (instance.behavior == Behavior::bridge) {
                // The simulated pose: its tilt replaces the Z rotation and sets the clip frame.
                // Without one the bridge stays level, as before the countdown.
                const auto pose = instance.bridge < frame.bridgeCount ? frame.bridges[instance.bridge] : course::BridgePose{};
                auto& prototype = *instance.prototype;
                prototype.animate(pose.frame);
                const auto world = placement(instance.position, {instance.rotation.x, instance.rotation.y, pose.tilt},
                                             instance.scale);
                const auto eye = object::multiply(view.view, world);
                pending.push_back({&prototype, world, boneWorlds(prototype.model, world, boneLocals(prototype.model)),
                                   eye[11]});
                continue;
            }
            if (instance.behavior == Behavior::platform) {
                pending.push_back(platformPose(instance, frame, view));
                continue;
            }
            if (instance.behavior == Behavior::floor) {
                pending.push_back(floorPose(instance, frame, view));
                continue;
            }
            if (instance.behavior == Behavior::piece) {
                const auto pose = instance.piece->between(frame.objectClock.raceTimer, frame.nextObjectClock.raceTimer,
                                                          frame.fraction);
                // The model takes the transform the last update copied (0x80819400), one calcRPY
                // round behind the collision: updates - 1 rounds in every phase, on the tick's own
                // clock. This stepper is the renderer's, so redraws never reach the simulation.
                const auto updates = frame.objectClock.updates;
                const auto radians = instance.pieceRotation->after(updates ? updates - 1 : 0);
                constexpr float toDegrees = 180 / std::numbers::pi_v<float>;
                const Vec3 rotation{radians[0] * toDegrees, radians[1] * toDegrees, radians[2] * toDegrees};
                const auto world = placement(vec(pose.position), rotation, instance.scale);
                pending.push_back({instance.prototype, world, {}, object::multiply(view.view, world)[11]});
                continue;
            }
            if (instance.behavior == Behavior::mover) {
                for (const auto& mover : instance.movers)
                    if (!mover.pose(frame.objectClock).removed) pending.push_back(moverPose(instance, mover, frame, view));
                continue;
            }
            // Taken item boxes hide and then grow back as the race items report.
            ItemBoxView box{.center = {instance.world[3], instance.world[7], instance.world[11]}};
            if (instance.box >= 0 && unsigned(instance.box) < frame.items.boxes.size()) box = frame.items.boxes[instance.box];
            if (!box.visible) continue;
            const auto world = worldAt(instance, tick, box);
            const auto eye = object::multiply(view.view, world);
            pending.push_back({instance.prototype, world, {}, eye[11]});
        }
        // Traffic as the scene left it, blended between updates there. The pose keeps the
        // vehicle's up and squares its forward to it, as the race's own transform does.
        for (const auto& vehicle : frame.traffic) {
            const auto model = traffic.find(vehicle.row);
            if (!vehicle.visible || model == traffic.end() || !frame.presence.drawn(vehicle.row)) continue;
            const Vec3 y = normalized(vehicle.up), z = normalized(vehicle.forward - y * dot(vehicle.forward, y));
            if (length(y) == 0 || length(z) == 0) continue;
            const Vec3 x = cross(y, z), s = vehicle.scale, p = vehicle.position;
            const Matrix world{x.x * s.x, y.x * s.y, z.x * s.z, p.x, x.y * s.x, y.y * s.y, z.y * s.z, p.y,
                               x.z * s.x, y.z * s.y, z.z * s.z, p.z};
            pending.push_back({model->second, world, {}, object::multiply(view.view, world)[11]});
        }
        addItems(frame, pending);
        battleObjects(frame, pending);
        if (signal)
            for (auto& part : signal->parts(frame, lights)) {
                const auto eye = object::multiply(view.view, part.world);
                pending.push_back({part.prototype, part.world, std::move(part.bones), eye[11]});
            }
        for (const bool translucent : {false, true}) {
            if (translucent)
                std::stable_sort(pending.begin(), pending.end(),
                                 [](const Pending& a, const Pending& b) { return a.depth < b.depth; });
            for (const auto& p : pending) {
                // Blended item parts follow the racers in drawItemEffects.
                const unsigned passes = !translucent         ? opaquePass
                                        : isItem(p.prototype) ? unblendedPass
                                                              : unblendedPass | blendedPass;
                if (!(p.prototype->passes & passes)) continue;
                if (p.burstFrame >= 0) poseBurst(p.burstFrame, p.burstColors);
                const auto& model = p.prototype->model;
                submit(*p.prototype, p.world, p.bones.empty() ? boneWorlds(model, p.world, boneLocals(model)) : p.bones,
                       view, passes);
            }
        }
    }

    void drawItemEffects(const RaceFrame& frame) {
        std::vector<Pending> pending;
        addItems(frame, pending);
        std::erase_if(pending, [](const Pending& p) { return !(p.prototype->passes & blendedPass); });
        if (pending.empty()) return;
        const SavedState saved;
        begin(frame.view);
        std::stable_sort(pending.begin(), pending.end(), [](const Pending& a, const Pending& b) { return a.depth < b.depth; });
        for (const auto& p : pending) {
            if (p.burstFrame >= 0) poseBurst(p.burstFrame, p.burstColors);
            const auto& model = p.prototype->model;
            submit(*p.prototype, p.world, p.bones.empty() ? boneWorlds(model, p.world, boneLocals(model)) : p.bones,
                   frame.view, blendedPass);
        }
    }

    // Draws the prototype's batches in the given passes.
    void submit(Prototype& prototype, const Matrix& world, const std::vector<Matrix>& bones, const course::View& view,
                unsigned passes) {
        const auto& camera = view.view;
        const auto& model = prototype.model;
        // Depth of the object's origin, in the course pass's depth mapping.
        const auto origin = object::multiply(camera, world);
        const float ez = origin[11];
        const float originDepth = ez < 0 ? (ez * view.projection[10] + view.projection[11]) * (14092862.f / 16777216.f) / -ez + 1.f
                                         : -1.f;
        PoseBlock pose{};
        for (unsigned slot = 0; slot < model.matrices.size(); ++slot) {
            const auto& envelope = model.matrices[slot];
            if (envelope.empty()) continue;
            Matrix eye;
            if (envelope.size() == 1) {
                const auto bone = envelope.front().first;
                eye = object::multiply(camera, bones[bone]);
                billboard(eye, model.bones[bone].billboard);
            } else {
                Matrix blended{};
                for (const auto& [bone, weight] : envelope) {
                    const auto m = object::multiply(bones[bone], model.bones[bone].inverse);
                    for (unsigned k = 0; k < 12; ++k) blended[k] += weight * m[k];
                }
                eye = object::multiply(camera, blended);
            }
            const auto normal = normalMatrix(eye);
            for (unsigned r = 0; r < 3; ++r) {
                for (unsigned c = 0; c < 4; ++c) pose.position[3 * slot + r][c] = eye[4 * r + c];
                for (unsigned c = 0; c < 3; ++c) pose.normal[3 * slot + r][c] = normal[3 * r + c];
            }
        }
        glNamedBufferSubData(poseBuffer, 0, sizeof pose, &pose);
        glBindVertexArray(prototype.vertices);
        for (const auto& batch : prototype.batches) {
            const auto& draw = model.draws[batch.draw];
            const auto& material = model.materials[batch.material];
            if (!(batch.pass & passes) || !model.bones[draw.bone].visible || !material.problem.empty()) continue;
            // Crowd faces are generated at run time from the console's Mii data.
            if (std::any_of(material.samplers.begin(), material.samplers.end(),
                            [](const auto& s) { return s.texture == "Mii_Faces_dummy"; }))
                continue;
            auto block = prototype.blocks[batch.material];
            const auto zmode = material.bp[0x40], blend = material.bp[0x41];
            // Background quads without a depth test were covered by the later
            // course. Keep them only where the scene behind lies beyond the object.
            const bool behind = prototype.background && !bits(zmode, 0, 1);
            if (behind && originDepth < 0) continue;
            block.fixedDepth[0] = behind ? originDepth : -1.f;
            for (unsigned t = 0; t < material.texgens && t < material.samplers.size(); ++t) {
                const auto& s = material.samplers[t];
                const auto m = srt(s, material.centered);
                float* post = &block.postMatrix[3 * t][0];
                std::fill(post, post + 12, 0.f);
                block.texgen[t][2] = s.mapping == 2;
                if (s.mapping == 2) {
                    // Projected coordinates are homogeneous, so translations scale with q.
                    for (unsigned r = 0; r < 2; ++r) {
                        post[4 * r] = m[3 * r];
                        post[4 * r + 1] = m[3 * r + 1];
                        post[4 * r + 2] = m[3 * r + 2];
                    }
                    post[10] = 1;
                } else if (s.mapping != 0) {
                    // Environment mappings take unit normals to the texture square.
                    const float e[6] = {.5f, 0, .5f, 0, -.5f, .5f};
                    for (unsigned r = 0; r < 2; ++r) {
                        post[4 * r + 0] = m[3 * r] * e[0] + m[3 * r + 1] * e[3];
                        post[4 * r + 1] = m[3 * r] * e[1] + m[3 * r + 1] * e[4];
                        post[4 * r + 3] = m[3 * r] * e[2] + m[3 * r + 1] * e[5] + m[3 * r + 2];
                    }
                    post[11] = 1;
                } else {
                    for (unsigned r = 0; r < 2; ++r) {
                        post[4 * r] = m[3 * r];
                        post[4 * r + 1] = m[3 * r + 1];
                        post[4 * r + 3] = m[3 * r + 2];
                    }
                    post[10] = 1;
                }
            }
            glNamedBufferSubData(materialBuffer, 0, sizeof block, &block);
            for (unsigned i = 0; i < material.samplers.size(); ++i) {
                glBindTextureUnit(i, prototype.images.at(material.samplers[i].texture));
                glBindSampler(i, prototype.samplers[batch.material][i]);
            }
            toggle(GL_DEPTH_TEST, bits(zmode, 0, 1) || prototype.background);
            glDepthFunc(prototype.background ? GL_LEQUAL : compareFunction[bits(zmode, 1, 3)]);
            glDepthMask(bits(zmode, 0, 1) && bits(zmode, 4, 1));
            toggle(GL_CULL_FACE, material.cull != 0);
            glCullFace(material.cull == 1 ? GL_FRONT : material.cull == 3 ? GL_FRONT_AND_BACK : GL_BACK);
            // Materials mask out the update bits; the scene enables color writes.
            glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
            if (bits(blend, 0, 1)) {
                glEnablei(GL_BLEND, 0);
                if (bits(blend, 11, 1)) {
                    glBlendEquationi(0, GL_FUNC_REVERSE_SUBTRACT);
                    glBlendFunci(0, GL_ONE, GL_ONE);
                } else {
                    glBlendEquationi(0, GL_FUNC_ADD);
                    glBlendFunci(0, sourceFactor(bits(blend, 8, 3)), destinationFactor(bits(blend, 5, 3)));
                }
            } else {
                glDisablei(GL_BLEND, 0);
            }
            glDrawArrays(GL_TRIANGLES, batch.first, batch.count);
        }
    }
};

ObjectRenderer::ObjectRenderer(const std::filesystem::path&, const std::filesystem::path& mod,
                               const course::CourseAssets& assets, const Selection& selection, const rider::Grid&)
    : impl(std::make_unique<Impl>(assets, selection, !mod.empty())) {}

ObjectRenderer::~ObjectRenderer() = default;

void ObjectRenderer::update(const RaceFrame& frame) {
    // Advance route states ahead of presentation so drawing never steps far.
    const auto tick = unsigned(std::max(0.f, frame.animationTick)) + 2;
    for (auto& instance : impl->instances)
        if (instance.airship) instance.airship->at(tick);
    if (impl->signal) {
        const auto& kart = frame.racers.front().state;
        auto vector = [](course::Position3 p) { return Vec3{p[0], p[1], p[2]}; };
        const bool grid = frame.status.phase != Phase::flyover;
        impl->signal->motion.update(grid ? frame.status.gridTick : 0,
                                    {vector(kart.position), vector(kart.direction), vector(kart.forward)});
    }
}

void ObjectRenderer::draw(const RaceFrame& frame) { impl->draw(frame); }
void ObjectRenderer::drawItemEffects(const RaceFrame& frame) { impl->drawItemEffects(frame); }

const std::vector<std::string>& ObjectRenderer::diagnostics() const { return impl->notes; }

}  // namespace native::race
