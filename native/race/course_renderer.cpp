#include "course_renderer.hpp"

#include "course_assets.hpp"
#include "course_camera.hpp"
#include "course_effects.hpp"
#include "course_model.hpp"
#include "course_shaders.hpp"

#define GL_GLEXT_PROTOTYPES
#include <GL/glcorearb.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <map>
#include <numbers>
#include <stdexcept>
#include <string>
#include <vector>

namespace native::course {
namespace {
using Triple = std::array<float, 3>;
using Matrix = std::array<float, 12>;

void require(bool condition, const char* reason) {
    if (!condition) throw std::runtime_error(std::string("Course renderer: ") + reason);
}

struct Resource {
    const Bytes& bytes;
    unsigned word(std::size_t offset) const {
        require(offset <= bytes.size() && bytes.size() - offset >= 4, "truncated material");
        return unsigned(bytes[offset]) << 24 | unsigned(bytes[offset + 1]) << 16 | unsigned(bytes[offset + 2]) << 8 |
               bytes[offset + 3];
    }
    unsigned field(std::size_t offset, unsigned tag) const {
        require(bytes.at(offset) == 0x61 && bytes.at(offset + 1) == tag, "unexpected material field");
        return word(offset + 1) & 0xffffff;
    }
    float number(std::size_t offset) const {
        float value = std::bit_cast<float>(word(offset));
        require(std::isfinite(value), "invalid light position");
        return value;
    }
};

struct Sun {
    Triple position{}, color{}, ambient{};
    bool directional{};

    // Light `index` of the course lighting. The scene is lit by light 0.
    Sun(const Archive& members, const Archive& common, unsigned index = 0) {
        const auto local = members.find("posteffect/posteffect.blight");
        const Resource light{local == members.end() ? common.at("lightset/default.blight") : local->second};
        require(light.word(0) == 0x4c474854 && light.word(4) <= light.bytes.size() && light.bytes.at(8) == 2,
                "bad lighting resource");
        constexpr unsigned first = 40;
        const unsigned count = light.word(16) >> 16;
        const unsigned ambience = first + 80 * count;
        // Some packs leave the byte count blank or pad the resource.
        // Check the light and ambient tables against the actual payload.
        const unsigned ambients = light.word(16) & 0xffff;
        const unsigned length = ambience + ambients * 8;
        require(ambients && length <= light.bytes.size() && (!light.word(4) || light.word(4) >= length),
                "truncated lighting resource");
        const unsigned entry = first + 80 * index;
        require(index < count && light.word(entry) == 0x4c4f424a && light.word(entry + 4) == 80 &&
                    light.bytes.at(entry + 18) <= 2,
                "invalid light");
        directional = light.bytes.at(entry + 18) == 2;
        for (unsigned i = 0; i < 3; ++i) {
            position[i] = light.number(entry + 24 + 4 * i);
            if (directional) position[i] -= light.number(entry + 36 + 4 * i);
            const float intensity = light.number(entry + 48) * light.bytes.at(entry + 52 + i);
            color[i] = int(std::clamp(intensity, 0.f, 255.f)) / 255.f;
            ambient[i] = light.bytes.at(ambience + i) / 255.f;
        }
        if (!directional) return;
        const auto [x, y, z] = position;
        const float distance = std::sqrt(x * x + y * y + z * z);
        require(distance > 0 && std::isfinite(distance), "invalid sun direction");
        for (auto& v : position) v = v * (1.f / distance) * 1.e10f;
    }
    Triple eyePosition(const Matrix& view) const {
        if (directional) return position;
        Triple eye;
        for (unsigned i = 0; i < 3; ++i) {
            const auto* row = view.data() + 4 * i;
            eye[i] = row[0] * position[0] + row[1] * position[1] + row[2] * position[2] + row[3];
        }
        return eye;
    }
};

Matrix combined(const Matrix& view, const Matrix& model) {
    Matrix result;
    for (int row = 0; row < 12; row += 4) {
        for (int col = 0; col < 4; ++col) {
            result[row + col] = std::fma(view[row + 2], model[col + 8],
                                         std::fma(view[row + 1], model[col + 4], view[row] * model[col]));
        }
        result[row + 3] += view[row + 3];
    }
    return result;
}

// Convert the authored material to color operations at load time. Each layer
// can mix texture, vertex tint and constants with an earlier layer's output.
using Quad = std::array<int, 4>;
struct Surface {
    static constexpr int maxStages = 16;
    using Stages = std::array<Quad, maxStages>;
    int stages{}, coverage{};
    bool blend{}, writeDepth{}, testDepth{};
    GLenum comparison{}, source{}, destination{}, operation{};
    std::array<Quad, 3> initial{};
    Stages layer{}, colorInputs{}, alphaInputs{}, modes{}, fixed{}, effects{};
    std::array<Quad, 4> swizzles{};
    std::array<float, 18> displacement{};
    std::array<GLuint, 8> samplers{};

    explicit Surface(const Material& material) {
        const Resource shader{material.shaderData}, data{material.materialData};
        const std::size_t table = data.word(60);
        coverage = data.field(table, 0xf3);
        const auto depth = data.field(table + 5, 0x40);
        testDepth = depth & 1;
        writeDepth = depth & 16;
        comparison = GL_NEVER + ((depth >> 1) & 7);
        const auto mix = data.field(table + 15, 0x41);
        blend = mix & 1;
        constexpr GLenum factors[] = {GL_ZERO,      GL_ONE,
                                      GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR,
                                      GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
                                      GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA};
        source = factors[(mix >> 8) & 7];
        if (source == GL_SRC_COLOR) source = GL_DST_COLOR;
        if (source == GL_ONE_MINUS_SRC_COLOR) source = GL_ONE_MINUS_DST_COLOR;
        destination = factors[(mix >> 5) & 7];
        operation = (mix & 0x800) ? GL_FUNC_REVERSE_SUBTRACT : GL_FUNC_ADD;
        require(material.samplers.size() <= 8 && material.stageCount > 0 && material.stageCount <= maxStages &&
                    material.channelCount > 0 && material.channelCount <= 2,
                "unexpected material layout");
        stages = int(material.stageCount);
        initial = material.registers;
        for (int i = 0; i < 4; ++i) {
            int rg = shader.field(37 + i * 20, 0xf6 + i * 2);
            int ba = shader.field(47 + i * 20, 0xf7 + i * 2);
            swizzles[i] = {rg & 3, (rg >> 2) & 3, ba & 3, (ba >> 2) & 3};
        }
        const auto indirectSources = shader.field(112, 0x27);
        for (int i = 0; i < stages; ++i) {
            // A 48-byte record holds two layers with separate color and
            // opacity equations, sharing texture and constant selectors.
            const int pair = i / 2, odd = i % 2, base = 128 + pair * 48;
            const int select = shader.field(base + 5, 0xf6 + pair) >> (4 + 10 * odd);
            const int order = shader.field(base + 10, 0x28 + pair) >> (12 * odd);
            const int color = shader.field(base + 15 + 5 * odd, 0xc0 + 2 * i);
            const int alpha = shader.field(base + 25 + 5 * odd, 0xc1 + 2 * i);
            const int offset = base + 35 + 5 * odd;
            const auto tag = shader.bytes.at(offset + 1);
            require(tag >= 0x10 && tag <= 0x1f, "invalid material displacement slot");
            const int shift = shader.field(offset, tag);
            const int map = order & 7;
            const int coord = (order >> 3) & 7;
            const int channel = (order >> 7) & 7;
            layer[i] = {(order & 64) && map < int(material.samplers.size()) ? map : -1, coord, channel, alpha & 15};
            for (int k = 0; k < 4; ++k) {
                colorInputs[i][k] = (color >> (12 - 4 * k)) & 15;
                alphaInputs[i][k] = (alpha >> (13 - 3 * k)) & 7;
                fixed[i][k] = constant(material, k == 3 ? (select >> 5) & 31 : select & 31, k);
            }
            modes[i] = {color >> 22, alpha >> 22, (color >> 16) & 63, (alpha >> 16) & 63};
            const int index = shift & 3;
            const int displacementSource = indirectSources >> (6 * index);
            const int matrix = (shift >> 9) & 15;
            effects[i][0] = -1;
            if (matrix < 1 || matrix > 3 || (displacementSource & 7) >= int(material.samplers.size())) continue;
            const auto start = table + 170 + 15 * (matrix - 1);
            // Some custom materials declare displacement but omit the
            // matrix. An empty slot contributes no texture offset.
            if (data.bytes.at(start) == 0) {
                require(start + 15 <= data.bytes.size() &&
                            std::all_of(data.bytes.begin() + start, data.bytes.begin() + start + 15,
                                        [](std::uint8_t x) { return x == 0; }),
                        "invalid displacement matrix");
                continue;
            }
            decodeMatrix(data, start, matrix - 1);
            effects[i] = {displacementSource & 7, (displacementSource >> 3) & 7, (matrix - 1) * 2, (shift >> 4) & 7};
        }
    }

    static int constant(const Material& material, int id, int channel) {
        if (id < 8) return id == 0 ? 255 : 32 * (8 - id);
        if (id < 12) return 0;
        if (id < 16) return channel == 3 ? 0 : material.konst[id - 12][channel];
        return material.konst[id & 3][(id - 16) / 4];
    }
    void decodeMatrix(const Resource& data, std::size_t table, unsigned index) {
        std::array<unsigned, 3> column{};
        int exponent = 0;
        for (unsigned i = 0; i < 3; ++i) {
            column[i] = data.field(table + 5 * i, 6 + 3 * index + i);
            exponent |= (column[i] >> 22) << (2 * i);
        }
        for (unsigned i = 0; i < 6; ++i) {
            const unsigned bits = (column[i % 3] >> (i / 3 * 11)) & 2047;
            displacement[6 * index + i] = std::ldexp(float(int(bits ^ 1024) - 1024), exponent - 27);
        }
    }

    void bind() const {
        glUniform1i(40, stages);
        glUniform1i(41, coverage);
        glUniform4iv(42, 3, initial[0].data());
        glUniform4iv(45, 4, swizzles[0].data());
        glUniform3fv(49, 6, displacement.data());
        glUniform4iv(55, stages, layer[0].data());
        glUniform4iv(71, stages, colorInputs[0].data());
        glUniform4iv(87, stages, alphaInputs[0].data());
        glUniform4iv(103, stages, modes[0].data());
        glUniform4iv(119, stages, fixed[0].data());
        glUniform4iv(135, stages, effects[0].data());
        glDepthMask(writeDepth);
        glDepthFunc(testDepth ? comparison : GL_ALWAYS);
        if (blend) {
            glEnablei(GL_BLEND, 0);
            glBlendEquationi(0, operation);
            glBlendFunci(0, source, destination);
        } else
            glDisablei(GL_BLEND, 0);
    }
};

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
struct SavedState {
    GLint program = integer(GL_CURRENT_PROGRAM), vertices = integer(GL_VERTEX_ARRAY_BINDING);
    GLint target = integer(GL_DRAW_FRAMEBUFFER_BINDING), active = integer(GL_ACTIVE_TEXTURE);
    GLint front = integer(GL_FRONT_FACE), cull = integer(GL_CULL_FACE_MODE);
    GLint depth = integer(GL_DEPTH_FUNC), write = integer(GL_DEPTH_WRITEMASK);
    GLint origin = integer(GL_CLIP_ORIGIN), mode = integer(GL_CLIP_DEPTH_MODE);
    GLboolean blend = glIsEnabledi(GL_BLEND, 0), scissor = glIsEnabledi(GL_SCISSOR_TEST, 0);
    static constexpr GLenum caps[] = {GL_DEPTH_TEST,
                                      GL_CULL_FACE,
                                      GL_DITHER,
                                      GL_STENCIL_TEST,
                                      GL_COLOR_LOGIC_OP,
                                      GL_RASTERIZER_DISCARD,
                                      GL_POLYGON_OFFSET_FILL,
                                      GL_DEPTH_CLAMP,
                                      GL_FRAMEBUFFER_SRGB,
                                      GL_SAMPLE_ALPHA_TO_COVERAGE,
                                      GL_SAMPLE_ALPHA_TO_ONE,
                                      GL_SAMPLE_COVERAGE,
                                      GL_SAMPLE_MASK};
    static constexpr GLenum blendKeys[] = {GL_BLEND_SRC_RGB,   GL_BLEND_DST_RGB,      GL_BLEND_SRC_ALPHA,
                                           GL_BLEND_DST_ALPHA, GL_BLEND_EQUATION_RGB, GL_BLEND_EQUATION_ALPHA};
    GLboolean enabled[std::size(caps)]{}, mask[4]{};
    GLint equation[std::size(blendKeys)]{}, textures[8]{}, samplers[8]{};
    GLint storage = integer(GL_SHADER_STORAGE_BUFFER_BINDING), slot{};
    GLint64 start{}, size{};
    GLint bounds[4]{}, polygon[2]{};
    GLfloat viewport[4]{};
    GLdouble range[2]{};

    SavedState() {
        glGetFloati_v(GL_VIEWPORT, 0, viewport);
        glGetIntegeri_v(GL_SCISSOR_BOX, 0, bounds);
        glGetIntegerv(GL_POLYGON_MODE, polygon);
        glGetDoublei_v(GL_DEPTH_RANGE, 0, range);
        glGetBooleani_v(GL_COLOR_WRITEMASK, 0, mask);
        glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING, 0, &slot);
        glGetInteger64i_v(GL_SHADER_STORAGE_BUFFER_START, 0, &start);
        glGetInteger64i_v(GL_SHADER_STORAGE_BUFFER_SIZE, 0, &size);
        for (unsigned i = 0; i < std::size(textures); ++i) {
            glGetIntegeri_v(GL_TEXTURE_BINDING_2D, i, &textures[i]);
            glGetIntegeri_v(GL_SAMPLER_BINDING, i, &samplers[i]);
            // Unbound material slots can reuse an earlier draw's texture,
            // but must never sample a texture left by a different scene.
            glActiveTexture(GL_TEXTURE0 + i);
            glBindTexture(GL_TEXTURE_2D, 0);
            glBindSampler(i, 0);
        }
        glActiveTexture(active);
        for (unsigned i = 0; i < std::size(blendKeys); ++i) glGetIntegeri_v(blendKeys[i], 0, &equation[i]);
        for (unsigned i = 0; i < std::size(caps); ++i) {
            enabled[i] = glIsEnabled(caps[i]);
            glDisable(caps[i]);
        }
        glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
        glViewportIndexedf(0, 0, 0, 640, 528);
        glDepthRangeIndexed(0, 0, 1);
        glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
        glScissorIndexed(0, 0, 0, CourseRenderer::width, CourseRenderer::height);
        glEnablei(GL_SCISSOR_TEST, 0);
        glDisablei(GL_BLEND, 0);
        glBlendEquationi(0, GL_FUNC_ADD);
        glBlendFunci(0, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glFrontFace(GL_CCW);
        glCullFace(GL_BACK);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LEQUAL);
        glDepthMask(GL_TRUE);
        glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    }

    ~SavedState() {
        glBindVertexArray(vertices);
        glUseProgram(program);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target);
        if (slot && size > 0)
            glBindBufferRange(GL_SHADER_STORAGE_BUFFER, 0, slot, start, size);
        else
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, slot);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, storage);
        for (unsigned i = 0; i < std::size(textures); ++i) {
            glActiveTexture(GL_TEXTURE0 + i);
            glBindTexture(GL_TEXTURE_2D, textures[i]);
            glBindSampler(i, samplers[i]);
        }
        glActiveTexture(active);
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

// A renderer can leave a cropped viewport or an alpha-only write mask.
// Start each subsequent display pass with a full, opaque color target.
void prepareOverlay(int width, int height) {
    for (const auto cap : SavedState::caps) glDisable(cap);
    glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    glViewportIndexedf(0, 0, 0, width, height);
    glScissorIndexed(0, 0, 0, CourseRenderer::width, CourseRenderer::height);
    glEnablei(GL_SCISSOR_TEST, 0);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDisablei(GL_BLEND, 0);
    glBlendEquationi(0, GL_FUNC_ADD);
    glBlendFunci(0, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
}

struct PixelTransfer {
    GLenum binding;
    GLint previous;
    std::array<GLenum, 4> keys;
    GLint values[4]{};

    explicit PixelTransfer(bool upload)
        : binding(upload ? GL_PIXEL_UNPACK_BUFFER : GL_PIXEL_PACK_BUFFER),
          previous(integer(upload ? GL_PIXEL_UNPACK_BUFFER_BINDING : GL_PIXEL_PACK_BUFFER_BINDING)),
          keys(upload ? std::array<GLenum, 4>{GL_UNPACK_ALIGNMENT, GL_UNPACK_ROW_LENGTH, GL_UNPACK_SKIP_ROWS,
                                              GL_UNPACK_SKIP_PIXELS}
                      : std::array<GLenum, 4>{GL_PACK_ALIGNMENT, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_ROWS,
                                              GL_PACK_SKIP_PIXELS}) {
        glBindBuffer(binding, 0);
        for (int k = 0; k < 4; ++k) {
            values[k] = integer(keys[k]);
            glPixelStorei(keys[k], k ? 0 : 1);
        }
    }
    ~PixelTransfer() {
        for (int k = 0; k < 4; ++k) glPixelStorei(keys[k], values[k]);
        glBindBuffer(binding, previous);
    }
};

void compile(GLuint program, GLenum type, const char* text) {
    const GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &text, nullptr);
    glCompileShader(shader);
    GLint compiled{};
    glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (!compiled) {
        char log[4096]{};
        glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
        glDeleteShader(shader);
        throw std::runtime_error(std::string("Course shader failed: ") + log);
    }
    glAttachShader(program, shader);
    glDeleteShader(shader);
}

GLuint link(const char* vertex, const char* fragment) {
    const auto program = glCreateProgram();
    try {
        compile(program, GL_VERTEX_SHADER, vertex);
        compile(program, GL_FRAGMENT_SHADER, fragment);
        glLinkProgram(program);
        GLint linked = 0;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if (!linked) {
            char log[4096]{};
            glGetProgramInfoLog(program, sizeof(log), nullptr, log);
            throw std::runtime_error(std::string("Course program failed: ") + log);
        }
        return program;
    } catch (...) {
        glDeleteProgram(program);
        throw;
    }
}

struct Mesh {
    struct Batch {
        unsigned material;
        GLint start;
        GLsizei count;
    };
    std::vector<Surface> surfaces;
    std::map<std::string, GLuint> images;
    std::vector<Batch> batches;
    GLuint vertices{}, buffer{}, palette{};
    std::vector<Matrix> transforms;

    ~Mesh() {
        for (const auto& surface : surfaces) glDeleteSamplers(surface.samplers.size(), surface.samplers.data());
        for (const auto& [key, image] : images) glDeleteTextures(1, &image);
        glDeleteVertexArrays(1, &vertices);
        glDeleteBuffers(1, &buffer);
        glDeleteBuffers(1, &palette);
    }

    void upload(Model& model) {
        for (const auto& [key, levels] : model.textures) {
            auto& id = images[key];
            glCreateTextures(GL_TEXTURE_2D, 1, &id);
            glTextureStorage2D(id, levels.size(), GL_RGBA8, levels.front().width, levels.front().height);
            for (unsigned level = 0; level < levels.size(); ++level) {
                const auto& texture = levels[level];
                glTextureSubImage2D(id, level, 0, 0, texture.width, texture.height, GL_RGBA, GL_UNSIGNED_BYTE,
                                    texture.rgba.data());
            }
        }
        constexpr GLenum wrap[] = {GL_CLAMP_TO_EDGE, GL_REPEAT, GL_MIRRORED_REPEAT};
        constexpr GLenum filter[] = {GL_NEAREST,
                                     GL_LINEAR,
                                     GL_NEAREST_MIPMAP_NEAREST,
                                     GL_LINEAR_MIPMAP_NEAREST,
                                     GL_NEAREST_MIPMAP_LINEAR,
                                     GL_LINEAR_MIPMAP_LINEAR};
        for (const auto& material : model.materials) {
            auto& surface = surfaces.emplace_back(material);
            for (const auto& layer : material.samplers) {
                require(layer.minFilter < 6 && layer.magFilter < 2, "invalid sampler");
                // A light mapping that names a camera follows that camera instead.
                require(layer.mapping <= 4 && (layer.mapping || layer.uvSet <= 7) &&
                            (layer.mapping != 3 || (layer.cameraRef >= 32 && layer.lightRef < 128)),
                        "unsupported texture coordinates");
                auto& id = surface.samplers.at(layer.unit);
                glCreateSamplers(1, &id);
                glSamplerParameteri(id, GL_TEXTURE_WRAP_S, wrap[layer.wrapS]);
                glSamplerParameteri(id, GL_TEXTURE_WRAP_T, wrap[layer.wrapT]);
                glSamplerParameteri(id, GL_TEXTURE_MAG_FILTER, filter[layer.magFilter]);
                glSamplerParameteri(id, GL_TEXTURE_MIN_FILTER, filter[layer.minFilter]);
                const float bias = std::trunc(std::clamp(layer.bias, -4.f, 3.99f) * 32.f) / 32.f;
                glSamplerParameterf(id, GL_TEXTURE_LOD_BIAS, bias);
                if (const auto item = model.lod.find(layer.name); item != model.lod.end()) {
                    const auto [low, high] = item->second;
                    glSamplerParameterf(id, GL_TEXTURE_MIN_LOD, low);
                    glSamplerParameterf(id, GL_TEXTURE_MAX_LOD, high);
                }
            }
        }
        model.textures.clear();
        glCreateVertexArrays(1, &vertices);
        glCreateBuffers(1, &buffer);
        glCreateBuffers(1, &palette);
        // A draw can index several bones, even within one triangle.
        // Keep its visibility bone separate from each vertex's transform.
        unsigned count = 0;
        for (const auto& bone : model.bones) count = std::max(count, bone.matrix + 1);
        transforms.resize(count);
        std::vector<Vertex> data;
        std::size_t points = 0;
        for (const auto& draw : model.draws) points += draw.triangles.size();
        data.reserve(points);
        for (const auto& draw : model.draws) {
            if (draw.triangles.empty()) continue;
            batches.push_back({draw.material, GLint(data.size()), GLsizei(draw.triangles.size())});
            for (const auto& vertex : draw.triangles) {
                require(vertex.matrix < count, "missing position matrix");
                data.push_back(vertex);
            }
        }
        model.draws.clear();
        if (data.empty()) return;
        glNamedBufferStorage(buffer, data.size() * sizeof(Vertex), data.data(), 0);
        glVertexArrayVertexBuffer(vertices, 0, buffer, 0, sizeof(Vertex));
        auto bind = [&](unsigned attribute, unsigned count, unsigned offset, bool color = false) {
            glEnableVertexArrayAttrib(vertices, attribute);
            glVertexArrayAttribBinding(vertices, attribute, 0);
            glVertexArrayAttribFormat(vertices, attribute, count, color ? GL_UNSIGNED_BYTE : GL_FLOAT, color, offset);
        };
        bind(0, 3, offsetof(Vertex, position));
        bind(1, 3, offsetof(Vertex, normal));
        bind(2, 2, offsetof(Vertex, uv));
        bind(3, 2, offsetof(Vertex, uv1));
        for (unsigned k = 0; k < 6; ++k) bind(k + 4, 2, offsetof(Vertex, extraUV) + k * sizeof(Vertex::uv));
        bind(10, 4, offsetof(Vertex, color), true);
        bind(11, 4, offsetof(Vertex, color1), true);
        glEnableVertexArrayAttrib(vertices, 12);
        glVertexArrayAttribBinding(vertices, 12, 0);
        glVertexArrayAttribIFormat(vertices, 12, 1, GL_UNSIGNED_INT, offsetof(Vertex, matrix));
    }

    void draw(Model& model, const View& view, float tick, const std::map<unsigned, Sun>& lights) {
        if (batches.empty()) return;
        animate(model, tick);
        for (const auto& bone : model.bones) transforms.at(bone.matrix) = combined(view.view, bone.bind);
        glNamedBufferData(palette, transforms.size() * sizeof(Matrix), transforms.data(), GL_STREAM_DRAW);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, palette);
        // The image projector uses the continuous lens angle. The camera's
        // geometry projection rounds through an interpolated sine table.
        const float halfY = .5f / std::tan(view.fovY * (std::numbers::pi_v<float> / 360));
        const float halfX = halfY / view.aspect;
        glBindVertexArray(vertices);
        for (const auto& batch : batches) {
            const auto& material = model.materials.at(batch.material);
            const auto& surface = surfaces.at(batch.material);
            surface.bind();
            for (int i = 0; i < 2; ++i) {
                const auto& channel = material.channels[i];
                const auto& c = channel.material;
                glUniform4f(31 + i, c[0] / 255.f, c[1] / 255.f, c[2] / 255.f, c[3] / 255.f);
                glUniform3i(33 + i, channel.colorControl & 1, channel.alphaControl & 1,
                            material.lightSet >= 0 && (channel.colorControl & 2));
            }
            std::array<int, 8> sources{};
            std::array<float, 64> matrices{};
            for (const auto& sampler : material.samplers) {
                const unsigned i = sampler.unit;
                if (const auto item = images.find(sampler.name); item != images.end()) {
                    glBindTextureUnit(i, item->second);
                    glBindSampler(i, surface.samplers.at(i));
                }
                auto* rows = matrices.data() + i * 8;
                if (sampler.mapping == 3) {
                    sources[i] = 11;
                    const auto light = lights.at(sampler.lightRef).eyePosition(view.view);
                    const auto m = lightTextureMatrix(sampler, light, view.view);
                    std::copy(m.begin(), m.end(), rows);
                    continue;
                }
                auto m = textureMatrix(sampler);
                sources[i] = sampler.uvSet;
                if (sampler.mapping == 1 || sampler.mapping == 4) {
                    sources[i] = sampler.mapping == 1 ? 8 : 10;
                    for (int row : {0, 3}) {
                        m[row] *= .5f;
                        m[row + 1] *= -.5f;
                        m[row + 2] += (m[row] - m[row + 1]);
                    }
                } else if (sampler.mapping == 2) {
                    sources[i] = 9;
                    for (int row : {0, 3}) {
                        m[row + 2] = -(.5f * (m[row] + m[row + 1]) + m[row + 2]);
                        m[row] *= halfX;
                        m[row + 1] *= -halfY;
                    }
                }
                std::copy(m.begin(), m.begin() + 3, rows);
                std::copy(m.begin() + 3, m.end(), rows + 4);
            }
            glUniform1iv(20, 8, sources.data());
            glUniform4fv(4, 16, matrices.data());
            toggle(GL_CULL_FACE, material.cull != 0);
            glCullFace(material.cull == 1 ? GL_FRONT : material.cull == 3 ? GL_FRONT_AND_BACK : GL_BACK);
            glDrawArrays(GL_TRIANGLES, batch.start, batch.count);
        }
    }
};
}  // namespace

struct CourseRenderer::Impl {
    Models models;
    Sun sun;
    std::map<unsigned, Sun> lights;  // By the light mappings' references.
    Mesh road, sky;
    CourseEffects effects;
    GLuint program{}, display{}, target{}, color{}, depth{}, output{}, result{};
    Impl(const Archive& members, const Archive& common, bool glow)
        : models(loadCourseModels(members)), sun(members, common), effects(members, glow) {
        for (const auto* model : {&models.road, &models.sky})
            for (const auto& material : model->materials)
                for (const auto& sampler : material.samplers)
                    if (sampler.mapping == 3) lights.try_emplace(sampler.lightRef, members, common, sampler.lightRef);
    }
    ~Impl() {
        glDeleteProgram(display);
        glDeleteFramebuffers(1, &output);
        glDeleteTextures(1, &result);
        glDeleteProgram(program);
        glDeleteFramebuffers(1, &target);
        glDeleteTextures(1, &color);
        glDeleteTextures(1, &depth);
    }
    void init() {
        program = link(shaders::vertex, shaders::fragment);
        display = link(shaders::screen, shaders::resolve);
        const PixelTransfer upload(true);
        road.upload(models.road);
        sky.upload(models.sky);
        effects.init();
        glCreateFramebuffers(1, &output);
        glCreateTextures(GL_TEXTURE_2D, 1, &result);
        glTextureStorage2D(result, 1, GL_RGBA8, width, height);
        glNamedFramebufferTexture(output, GL_COLOR_ATTACHMENT0, result, 0);
        require(glCheckNamedFramebufferStatus(output, GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
                "invalid display target");
        glCreateFramebuffers(1, &target);
        glCreateTextures(GL_TEXTURE_2D, 1, &color);
        glTextureStorage2D(color, 1, GL_RGBA8, width, height);
        glNamedFramebufferTexture(target, GL_COLOR_ATTACHMENT0, color, 0);
        // A texture, so the depth blur can read it while drawing elsewhere.
        glCreateTextures(GL_TEXTURE_2D, 1, &depth);
        glTextureStorage2D(depth, 1, GL_DEPTH_COMPONENT32F, width, height);
        glNamedFramebufferTexture(target, GL_DEPTH_ATTACHMENT, depth, 0);
        require(glCheckNamedFramebufferStatus(target, GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
                "invalid target");
    }

    void start(const View& view, float tick) {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target);
        constexpr float black[] = {0, 0, 0, 1}, far = 1.f;
        glClearNamedFramebufferfv(target, GL_COLOR, 0, black);
        glClearNamedFramebufferfv(target, GL_DEPTH, 0, &far);
        submit(view, tick);
    }

    Bytes pixels(GLuint texture) const {
        const PixelTransfer download(false);
        Bytes rgba(width * height * 4);
        glGetTextureImage(texture, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.size(), rgba.data());
        return rgba;
    }

    void submit(const View& view, float tick) {
        require(view.fovY > 0 && view.fovY < 180 && view.aspect > 0 && std::isfinite(view.aspect),
                "invalid camera lens");
        glUseProgram(program);
        glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
        glUniform4f(3, view.projection[0], view.projection[5], view.projection[10], view.projection[11]);
        glUniform3fv(28, 1, sun.eyePosition(view.view).data());
        glUniform3fv(29, 1, sun.color.data());
        glUniform3fv(30, 1, sun.ambient.data());
        sky.draw(models.sky, view, tick, lights);
        road.draw(models.road, view, tick, lights);
    }
};

// Disc courses come from Race/Course. Retro Rewind loads every course from its own folders.
CourseRenderer::CourseRenderer(const CourseAssets& assets)
    : CourseRenderer(assets.members, assets.common, assets.archive.starts_with("Race/Course/")) {}
CourseRenderer::CourseRenderer(const Archive& members, const Archive& common, bool glow)
    : impl(std::make_unique<Impl>(members, common, glow)) {
    impl->init();
}
CourseRenderer::~CourseRenderer() = default;

void CourseRenderer::draw(const View& view, float tick) {
    const SavedState state;
    impl->submit(view, tick);
}

Bytes CourseRenderer::render(const View& view, float tick) {
    const SavedState state;
    impl->start(view, tick);
    return impl->pixels(impl->color);
}

Bytes CourseRenderer::compose(const View& view, float tick, const std::function<void()>& world,
                              const std::function<void()>& hud, unsigned fade, bool mirror) {
    const SavedState state;
    impl->start(view, tick);
    glDepthMask(GL_TRUE);
    glDepthFunc(GL_LEQUAL);
    glDisable(GL_CULL_FACE);
    glDisablei(GL_BLEND, 0);
    glBlendEquationi(0, GL_FUNC_ADD);
    glBlendFunci(0, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    if (world) world();
    impl->effects.apply(impl->target, impl->color, impl->depth, view);
    prepareOverlay(640, 528);
    // Mirror the scene before overlaying text and display controls.
    const GLuint source = mirror ? impl->result : impl->color;
    const GLuint destination = mirror ? impl->color : impl->result;
    if (mirror) {
        glBlitNamedFramebuffer(impl->target, impl->output, 0, 0, width, height, width, 0, 0, height,
                               GL_COLOR_BUFFER_BIT, GL_NEAREST);
    }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, mirror ? impl->output : impl->target);
    if (hud) hud();

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, mirror ? impl->target : impl->output);
    prepareOverlay(width, height);
    glUseProgram(impl->display);
    glBindVertexArray(impl->road.vertices);
    glBindTextureUnit(0, source);
    glBindSampler(0, 0);
    glUniform1f(0, (255 - std::min(fade, 255u)) / 255.f);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    return impl->pixels(destination);
}
}  // namespace native::course
