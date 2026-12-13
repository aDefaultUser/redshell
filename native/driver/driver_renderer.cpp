#include "driver_renderer.hpp"

#include "driver_material.hpp"
#include "menu_resources.hpp"
#include "skeletal_animation.hpp"
#include "portrait/portrait_light.hpp"

#define GL_GLEXT_PROTOTYPES
#include <GL/glcorearb.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <ranges>
#include <stdexcept>
#include <string_view>

namespace native::driver {
namespace {

using back::Transform;
using back::Vector;
using Color = std::array<float,4>;
using UV = std::array<float,2>;

struct Projected {
    Color position, lighting;
    UV uv, normalUV;
};

using Registers = std::array<std::array<int,4>,4>;

// Every model's opaque list draws before any translucent list. The alpha
// pass then restores the opaque silhouette that blending overwrote.
enum class Pass { opaque, translucent, alpha };

constexpr auto vertexShader = R"(#version 450
layout(location=0) in vec4 clip;
layout(location=1) in vec4 light;
layout(location=2) in vec2 primary;
layout(location=3) in vec2 secondary;
out vec4 lighting;
out vec2 uv;
out vec2 normalUV;
void main() {
    gl_Position = clip;
    lighting = light;
    uv = primary;
    normalUV = secondary;
}
)";

constexpr auto fragmentShader = R"(#version 450
layout(binding=0) uniform sampler2D surface;
layout(binding=1) uniform sampler2D diffuseMap;
layout(binding=2) uniform sampler2D glossMap;
layout(location=0) uniform int character;
layout(location=1) uniform int glossAmount;
layout(location=2) uniform int opacity;
layout(location=3) uniform int threshold;
layout(location=4) uniform int alphaMode;
layout(location=5) uniform int blendPass;
layout(location=6) uniform int stageCount;
layout(location=7) uniform int alphaCompare;
layout(location=8) uniform ivec4 stages[16];  // color, alpha, order, konst selection
layout(location=24) uniform ivec4 konst[4];
layout(location=28) uniform ivec4 registers[4];  // prev, C0, C1, C2
layout(location=32) uniform ivec4 swaps[4];
in vec4 lighting;
in vec2 uv;
in vec2 normalUV;
out vec4 outputColor;
ivec4 channels(vec4 value) {
    return ivec4(round(clamp(value, 0.0, 1.0) * 255.0));
}
ivec4 sampleAt(sampler2D image, vec2 p) {
    vec2 size = textureSize(image, 0);
    return channels(texture(image, (p * size) / size));
}
ivec3 scale(ivec3 value, ivec3 factor) {
    return (value * (factor + (factor >> 7)) + 128) >> 8;
}
ivec4 sampleMap(int map, int coordinate) {
    vec2 p = coordinate == 0 ? uv : normalUV;
    return map == 0 ? sampleAt(surface, p) : map == 1 ? sampleAt(diffuseMap, p) : sampleAt(glossMap, p);
}
ivec4 swizzle(ivec4 c, int table) {
    ivec4 s = swaps[table];
    return ivec4(c[s.x], c[s.y], c[s.z], c[s.w]);
}
ivec3 konstColor(int select) {
    if (select < 8) return ivec3(select == 0 ? 255 : 32 * (8 - select));
    if (select < 12) return ivec3(0);
    if (select < 16) return konst[select - 12].rgb;
    return ivec3(konst[(select - 16) & 3][(select - 16) >> 2]);
}
int konstAlpha(int select) {
    if (select < 8) return select == 0 ? 255 : 32 * (8 - select);
    if (select < 16) return 0;
    return konst[(select - 16) & 3][(select - 16) >> 2];
}
// (d + bias +/- lerp(a, b, c)) * scale in the hardware's integer steps.
ivec3 combine(ivec3 a, ivec3 b, ivec3 c, ivec3 d, int mode) {
    a &= 255; b &= 255; c &= 255;
    int bias = (mode >> 16) & 3, subtract = (mode >> 18) & 1, factor = (mode >> 20) & 3;
    int shift = factor == 1 ? 1 : factor == 2 ? 2 : 0;
    ivec3 cc = c + (c >> 7);
    ivec3 mixed = (((a * (256 - cc) + b * cc) << shift) + (subtract == 1 ? 127 : 128)) >> 8;
    ivec3 base = (d + (bias == 1 ? 128 : bias == 2 ? -128 : 0)) << shift;
    ivec3 result = subtract == 1 ? base - mixed : base + mixed;
    if (factor == 3) result >>= 1;
    return ((mode >> 19) & 1) != 0 ? clamp(result, 0, 255) : clamp(result, -1024, 1023);
}
bool compare(int value, int function, int reference) {
    switch (function) {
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
ivec4 vehicleColor() {
    ivec4 regs[4] = registers;
    ivec4 tex = ivec4(255), ras = ivec4(0);
    int colorTarget = 0, alphaTarget = 0;
    for (int i = 0; i < stageCount; ++i) {
        ivec4 stage = stages[i];
        int order = stage.z;
        tex = ((order >> 6) & 1) != 0 ? swizzle(sampleMap(order & 7, (order >> 3) & 7), (stage.y >> 2) & 3)
                                       : ivec4(255);
        ras = ((order >> 7) & 7) == 0 ? swizzle(channels(lighting), stage.y & 3) : ivec4(0);
        ivec3 k = konstColor(stage.w & 31);
        int ka = konstAlpha((stage.w >> 5) & 31);
        ivec3 colorInputs[16] = ivec3[16](regs[0].rgb, regs[0].aaa, regs[1].rgb, regs[1].aaa, regs[2].rgb,
                                          regs[2].aaa, regs[3].rgb, regs[3].aaa, tex.rgb, tex.aaa, ras.rgb,
                                          ras.aaa, ivec3(255), ivec3(128), k, ivec3(0));
        int alphaInputs[8] = int[8](regs[0].a, regs[1].a, regs[2].a, regs[3].a, tex.a, ras.a, ka, 0);
        int c = stage.x, a = stage.y;
        ivec3 color = combine(colorInputs[(c >> 12) & 15], colorInputs[(c >> 8) & 15],
                              colorInputs[(c >> 4) & 15], colorInputs[c & 15], c);
        int alpha = combine(ivec3(alphaInputs[(a >> 13) & 7]), ivec3(alphaInputs[(a >> 10) & 7]),
                            ivec3(alphaInputs[(a >> 7) & 7]), ivec3(alphaInputs[(a >> 4) & 7]), a).x;
        colorTarget = (c >> 22) & 3;
        alphaTarget = (a >> 22) & 3;
        regs[colorTarget].rgb = color;
        regs[alphaTarget].a = alpha;
    }
    ivec4 result = clamp(ivec4(regs[colorTarget].rgb, regs[alphaTarget].a), 0, 255);
    bool first = compare(result.a, (alphaCompare >> 16) & 7, alphaCompare & 255);
    bool second = compare(result.a, (alphaCompare >> 19) & 7, (alphaCompare >> 8) & 255);
    int logic = (alphaCompare >> 22) & 3;
    if (!(logic == 0 ? first && second : logic == 1 ? first || second : logic == 2 ? first != second
                                                                                    : first == second))
        discard;
    return result;
}
void main() {
    ivec3 rgb;
    int alpha;
    if (character != 0) {
        ivec4 texel = sampleAt(surface, uv);
        ivec4 light = channels(lighting);
        ivec3 reflection = sampleAt(diffuseMap, normalUV).rgb;
        int gloss = scale(texel.aaa, ivec3(glossAmount)).x;
        if (alphaMode == 1) gloss = scale(texel.aaa, light.aaa).x;
        if (threshold > 0 && gloss < threshold) discard;
        alpha = opacity;
        if (alphaMode == 2) alpha = min(255, opacity + gloss);
        if (alphaMode == 3) alpha = gloss;
        ivec3 diffuse = min(ivec3(255),light.rgb + scale(reflection, light.aaa));
        ivec3 specular = sampleAt(glossMap, normalUV).rgb;
        rgb = scale(texel.rgb, diffuse) + scale(specular, scale(texel.aaa, light.aaa));
    } else {
        ivec4 result = vehicleColor();
        rgb = result.rgb;
        alpha = result.a;
    }
    // The pane filters the six-bit preview, including its hard alpha silhouette.
    rgb = min(rgb, ivec3(255));
    if (blendPass == 0) rgb = (rgb & 252) | (rgb >> 6);
    outputColor = vec4(rgb, alpha) / 255.0;
}
)";

float dot(Vector a, Vector b) {
    return a[0]*b[0] + a[1]*b[1] + a[2]*b[2];
}

Vector normalized(Vector v) {
    const float length = std::sqrt(dot(v, v));
    if (length > 0) for (float& n : v) n /= length;
    return v;
}

struct KeyLight {
    Vector source{}, color{}, ambient{};

    explicit KeyLight(const Bytes& file) {
        auto word = [&](unsigned p) {
            return std::uint32_t(file.at(p)) << 24 | std::uint32_t(file.at(p+1)) << 16 |
                   std::uint32_t(file.at(p+2)) << 8 | file.at(p+3);
        };
        auto real = [&](unsigned p) {
            const float v = std::bit_cast<float>(word(p));
            if (!std::isfinite(v)) throw std::runtime_error("Invalid driver light");
            return v;
        };
        constexpr unsigned light = 0x28;
        if (word(0) != 0x4c474854 || word(4) != file.size() || file.at(8) != 2 ||
            word(light) != 0x4c4f424a || word(light+4) != 0x50 || file.at(light+0x12) != 2)
            throw std::runtime_error("Invalid driver light set");
        const unsigned table = light + (word(0x10) >> 16) * 0x50;
        for (unsigned i = 0; i < 3; ++i) {
            source[i] = real(light+0x18+4*i) - real(light+0x24+4*i);
            color[i] = int(std::clamp(file.at(light+0x34+i) * real(light+0x30), 0.f, 255.f)) / 255.f;
            ambient[i] = file.at(table+i) / 255.f;
        }
        const float length = std::sqrt(dot(source, source));
        if (!(length > 0)) throw std::runtime_error("Missing driver light direction");
        const float inverse = 1.f / length;
        for (float& n : source) n = n * inverse * 1.e10f;
    }

    Color shade(const back::Vertex& vertex, Vector eye, Vector normal) const {
        Vector direction = source;
        for (unsigned i = 0; i < 3; ++i) direction[i] -= eye[i];
        const float diffuse = std::max(0.f, dot(normalized(direction), normal));
        Color result{};
        for (unsigned i = 0; i < 3; ++i)
            result[i] = (vertex.color[i] / 255.f) * std::min(1.f, ambient[i] + color[i] * diffuse);
        result[3] = vertex.color[3] / 255.f;
        return result;
    }
};

// The cart uses a centered reflection transform in object space. The driver's
// fabric instead uses a moving reflection frame attached to each joint.
struct Reflection {
    float xx{}, xy{}, x{}, yx{}, yy{}, y{};

    explicit Reflection(const back::Sampler& sampler) {
        const auto [sine,cosine] = back::sincosDegrees(sampler.rotation);
        const float s = sampler.scaleS, t = sampler.scaleT;
        xx = s * cosine * .5f;
        xy = s * sine * -.5f;
        yx = t * sine * -.5f;
        yy = t * cosine * -.5f;
        const float a = -.5f * cosine, b = .5f * sine - .5f;
        const float dx = s * ((a - b) - sampler.translateS);
        const float dy = 1.f + t * ((sampler.translateT + a) + b);
        x = (xx - xy) + dx;
        y = (yx - yy) + dy;
    }

    UV operator()(Vector n) const {
        return {xx * n[0] + xy * n[1] + x, yx * n[0] + yy * n[1] + y};
    }
};

GLint integer(GLenum key) {
    GLint value{};
    glGetIntegerv(key, &value);
    return value;
}

struct PixelTransfer {
    GLenum buffer;
    GLint original;
    std::array<GLenum,4> keys;
    std::array<GLint,4> values{};

    explicit PixelTransfer(bool packing)
        : buffer(packing ? GL_PIXEL_PACK_BUFFER : GL_PIXEL_UNPACK_BUFFER),
          original(integer(packing ? GL_PIXEL_PACK_BUFFER_BINDING : GL_PIXEL_UNPACK_BUFFER_BINDING)),
          keys(packing ? std::array<GLenum,4>{GL_PACK_ALIGNMENT, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_ROWS, GL_PACK_SKIP_PIXELS}
                       : std::array<GLenum,4>{GL_UNPACK_ALIGNMENT, GL_UNPACK_ROW_LENGTH, GL_UNPACK_SKIP_ROWS, GL_UNPACK_SKIP_PIXELS}) {
        glBindBuffer(buffer, 0);
        for (unsigned i = 0; i < keys.size(); ++i) {
            values[i] = integer(keys[i]);
            glPixelStorei(keys[i], i == 0 ? 1 : 0);
        }
    }
    ~PixelTransfer() {
        for (unsigned i = 0; i < keys.size(); ++i) glPixelStorei(keys[i], values[i]);
        glBindBuffer(buffer, original);
    }
};

struct SavedState {
    GLint program = integer(GL_CURRENT_PROGRAM), vertices = integer(GL_VERTEX_ARRAY_BINDING);
    GLint target = integer(GL_DRAW_FRAMEBUFFER_BINDING), active = integer(GL_ACTIVE_TEXTURE);
    GLint front = integer(GL_FRONT_FACE), cull = integer(GL_CULL_FACE_MODE);
    GLint depth = integer(GL_DEPTH_FUNC), write = integer(GL_DEPTH_WRITEMASK);
    GLint origin = integer(GL_CLIP_ORIGIN), mode = integer(GL_CLIP_DEPTH_MODE);
    GLboolean blend = glIsEnabledi(GL_BLEND, 0), scissor = glIsEnabledi(GL_SCISSOR_TEST, 0);
    static constexpr GLenum caps[] = {GL_DEPTH_TEST, GL_CULL_FACE, GL_DITHER, GL_STENCIL_TEST,
                                       GL_COLOR_LOGIC_OP, GL_RASTERIZER_DISCARD, GL_POLYGON_OFFSET_FILL};
    GLboolean enabled[std::size(caps)]{}, mask[4]{};
    static constexpr GLenum blendKeys[] = {GL_BLEND_SRC_RGB, GL_BLEND_DST_RGB, GL_BLEND_SRC_ALPHA,
                                            GL_BLEND_DST_ALPHA, GL_BLEND_EQUATION_RGB, GL_BLEND_EQUATION_ALPHA};
    GLint equation[std::size(blendKeys)]{};
    GLint textures[3]{}, samplers[3]{};
    GLfloat viewport[4]{};
    GLdouble range[2]{};

    SavedState() {
        for (unsigned i = 0; i < std::size(blendKeys); ++i) glGetIntegeri_v(blendKeys[i], 0, &equation[i]);
        glGetFloati_v(GL_VIEWPORT, 0, viewport);
        glGetDoublei_v(GL_DEPTH_RANGE, 0, range);
        glGetBooleani_v(GL_COLOR_WRITEMASK, 0, mask);
        for (unsigned i = 0; i < 3; ++i) {
            glGetIntegeri_v(GL_TEXTURE_BINDING_2D, i, &textures[i]);
            glGetIntegeri_v(GL_SAMPLER_BINDING, i, &samplers[i]);
            glBindSampler(i, 0);
        }
        for (unsigned i = 0; i < std::size(caps); ++i) {
            enabled[i] = glIsEnabled(caps[i]);
            glDisable(caps[i]);
        }
        glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
        glViewportIndexedf(0, 0, 0, 640, 528);
        glDepthRangeIndexed(0, 0, 1);
        glDisablei(GL_SCISSOR_TEST, 0);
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
        for (unsigned i = 0; i < 3; ++i) {
            glActiveTexture(GL_TEXTURE0 + i);
            glBindTexture(GL_TEXTURE_2D, textures[i]);
            glBindSampler(i, samplers[i]);
        }
        glActiveTexture(active);
        glViewportIndexedfv(0, viewport);
        glClipControl(origin, mode);
        glDepthRangeIndexed(0, range[0], range[1]);
        glFrontFace(front);
        glCullFace(cull);
        glDepthFunc(depth);
        glDepthMask(write);
        glColorMaski(0, mask[0], mask[1], mask[2], mask[3]);
        glBlendFuncSeparatei(0, equation[0], equation[1], equation[2], equation[3]);
        glBlendEquationSeparatei(0, equation[4], equation[5]);
        if (blend) glEnablei(GL_BLEND, 0); else glDisablei(GL_BLEND, 0);
        if (scissor) glEnablei(GL_SCISSOR_TEST, 0);
        for (unsigned i = 0; i < std::size(caps); ++i) {
            if (enabled[i]) glEnable(caps[i]);
            else glDisable(caps[i]);
        }
    }
};

void attach(GLuint program, GLenum type, const char* source) {
    const auto shader = glCreateShader(type);
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint ok{};
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char message[2048]{};
        glGetShaderInfoLog(shader, sizeof(message), nullptr, message);
        glDeleteShader(shader);
        throw std::runtime_error(std::string("Driver shader failed: ") + message);
    }
    glAttachShader(program, shader);
    glDeleteShader(shader);
}

struct Mesh {
    struct Surface {
        bool character;
        Reflection reflection;
        bool eyes, blend, depthWrite, reflectedBase, reflectedDetail;
        int gloss, opacity, threshold, alphaMode;
        // Vehicles evaluate their own combiner program.
        int stageCount, alphaCompare;
        std::array<std::array<int,4>,16> stages;
        Registers swaps, konst, registers;
    };
    std::vector<Surface> surfaces;
    std::map<std::string, GLuint> textures;
    std::vector<Projected> projected;

    ~Mesh() {
        for (const auto& [name,id] : textures) glDeleteTextures(1, &id);
    }

    void upload(const std::string& name, const Texture& source, const back::Sampler& sampler) {
        constexpr GLenum wrap[] = {GL_CLAMP_TO_EDGE, GL_REPEAT, GL_MIRRORED_REPEAT};
        auto [entry, inserted] = textures.try_emplace(name);
        if (!inserted) return;
        auto& image = entry->second;
        glCreateTextures(GL_TEXTURE_2D, 1, &image);
        glTextureStorage2D(image, 1, GL_RGBA8, source.width, source.height);
        glTextureParameteri(image, GL_TEXTURE_WRAP_S, wrap[sampler.wrapS]);
        glTextureParameteri(image, GL_TEXTURE_WRAP_T, wrap[sampler.wrapT]);
        glTextureParameteri(image, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTextureParameteri(image, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTextureSubImage2D(image, 0, 0, 0, source.width, source.height, GL_RGBA, GL_UNSIGNED_BYTE, source.rgba.data());
    }

    void load(const Resource& resource, const PortraitLight* maps) {
        const auto& model = resource.model;
        const auto programs = readMaterials(resource.brres, model);
        for (unsigned i = 0; i < model.materials.size(); ++i) {
            const auto& material = model.materials[i];
            const auto& program = programs.at(i);
            const auto& primary = program.stages.front();
            const auto& last = program.stages.back();
            const bool eyes = maps && material.name.find("eye") != std::string::npos;
            const auto& base = material.samplers.at(0);
            const auto& detail = material.samplers.size() > 1 ? material.samplers[1] : base;
            const auto opacity = [&](const MaterialStage& stage) {
                return material.konst.at((stage.konst >> 5) & 3)[3];
            };
            const int threshold = program.alphaCompare == 0x3f0000 ? 0 : int(program.alphaCompare & 255);
            const int alphaMode = last.alpha == 0x8df80 ? 2 : last.alpha == 0x8ff80 || last.alpha == 0x8f370 ||
                                  last.alpha == 0x8fa70 ? 3 : primary.alpha == 0x8f2f0 ? 1 : 0;
            if (program.stages.size() > 16 || std::ranges::any_of(program.stages, &MaterialStage::indirect))
                throw std::runtime_error("Unsupported driver material " + material.name);
            Surface& surface = surfaces.emplace_back(Surface{maps != nullptr,Reflection(detail),eyes,
                bool(program.blendMode & 1),bool(program.depthMode & 16),bool(base.mapping),bool(detail.mapping),
                opacity(primary),opacity(last),threshold,alphaMode,int(program.stages.size()),
                int(program.alphaCompare),{},{},material.konst,{}});
            for (unsigned k = 0; k < program.stages.size(); ++k) {
                const auto& stage = program.stages[k];
                surface.stages[k] = {int(stage.color),int(stage.alpha),int(stage.order),int(stage.konst)};
            }
            for (unsigned k = 0; k < 4; ++k) {
                for (unsigned c = 0; c < 4; ++c) surface.swaps[k][c] = int(program.swap[k][c]);
                if (k) surface.registers[k] = material.registers[k-1];
            }
            for (const auto& sampler : material.samplers) {
                if (maps && sampler.name == "lm_0") upload(sampler.name, maps->diffuse, sampler);
                else if (maps && sampler.name == "lm_1") upload(sampler.name, maps->specular, sampler);
                else if (eyes && sampler.unit == 0) {
                    for (const auto& [name, chain] : model.textures)
                        if (name == sampler.name || name.find("eye") != std::string::npos) upload(name, chain.front(), sampler);
                } else upload(sampler.name, model.textures.at(sampler.name).at(0), sampler);
            }
        }
        for (const auto& draw : model.draws) {
            const auto& material = model.materials.at(draw.material);
            const auto& mapping = material.samplers.at(0);
            for (const auto& vertex : draw.triangles) {
                auto& out = projected.emplace_back();
                out.uv = {vertex.uv[0] * mapping.scaleS, vertex.uv[1] * mapping.scaleT};
                if (material.samplers.size() > 1) {
                    const auto& detail = material.samplers[1];
                    out.normalUV = {vertex.uv[0] * detail.scaleS, vertex.uv[1] * detail.scaleT};
                }
            }
        }
    }

    void pose(const back::Model& model, const KeyLight& light, const back::Pose& pose) {
        auto out = projected.begin();
        for (const auto& draw : model.draws) {
            const auto& surface = surfaces.at(draw.material);
            for (const auto& v : draw.triangles) {
                const auto& joint = pose.matrices.at(v.matrix);
                const auto eyeNormal = joint.direction(v.normal);
                out->position = joint.project(v.position);
                out->lighting = light.shade(v, joint.eye(v.position), eyeNormal);
                const bool moving = surface.character && !surface.eyes;
                if (surface.reflectedDetail || surface.reflectedBase) {
                    const auto reflected = surface.reflection(moving ? eyeNormal : normalized(v.normal));
                    if (surface.reflectedDetail) out->normalUV = reflected;
                    if (surface.reflectedBase) out->uv = reflected;
                }
                ++out;
            }
        }
    }

    void draw(GLuint buffer, const back::Model& model, const std::string& eyeTexture, Pass pass) const {
        glNamedBufferData(buffer, projected.size() * sizeof(Projected), projected.data(), GL_STREAM_DRAW);
        const bool alphaOnly = pass == Pass::alpha;
        unsigned first = 0;
        for (const auto& draw : model.draws) {
            const auto& material = model.materials.at(draw.material);
            const auto& surface = surfaces.at(draw.material);
            if (draw.translucent != (pass == Pass::translucent)) {
                first += draw.triangles.size();
                continue;
            }
            if (surface.blend) glEnablei(GL_BLEND, 0);
            else glDisablei(GL_BLEND, 0);
            glDepthMask(surface.depthWrite);
            glColorMaski(0, !alphaOnly, !alphaOnly, !alphaOnly, !alphaOnly || !surface.blend);
            if (material.cull) glEnable(GL_CULL_FACE);
            else glDisable(GL_CULL_FACE);
            glUniform1i(0, surface.character);
            glUniform1i(1, surface.gloss);
            glUniform1i(2, surface.opacity);
            glUniform1i(3, surface.threshold);
            glUniform1i(4, surface.alphaMode);
            glUniform1i(5, surface.blend);
            glUniform1i(6, surface.stageCount);
            glUniform1i(7, surface.alphaCompare);
            glUniform4iv(8, 16, surface.stages[0].data());
            glUniform4iv(24, 4, surface.konst[0].data());
            glUniform4iv(28, 4, surface.registers[0].data());
            glUniform4iv(32, 4, surface.swaps[0].data());
            for (const auto& sampler : material.samplers) {
                const auto& key = surface.eyes && sampler.unit == 0 && textures.contains(eyeTexture) ? eyeTexture : sampler.name;
                glBindTextureUnit(sampler.unit, textures.at(key));
            }
            glDrawArrays(GL_TRIANGLES, first, draw.triangles.size());
            first += draw.triangles.size();
        }
    }
};

}  // namespace

struct Renderer::Impl {
    struct Preview {
        Selection models;
        Motion motion;
        Mesh driver, vehicle;
        std::string stem;

        Preview(Selection assets, const PortraitLight& maps, std::string name)
            : models(std::move(assets)), motion(models), stem(std::move(name)) {
            const PixelTransfer unpack(false);
            driver.load(models.driver, &maps);
            vehicle.load(models.vehicle, nullptr);
        }
    };
    Library library;
    KeyLight light;
    PortraitLight maps;
    std::unique_ptr<Preview> active;
    std::map<std::string, Bytes> icons;
    GLuint program{}, vao{}, buffer{}, target{}, depth{}, image{};
    static constexpr int x = 176, y = 100, size = 256;

    Impl(const std::filesystem::path& files, const std::filesystem::path& mod, const MenuResources& resources)
        : library(files, mod), light(resources.at("parameter/default.blight")),
          maps(portraitLight({{"mii_capture.blight",resources.at("parameter/default.blight")},
                              {"mii_capture.blmap",resources.at("parameter/default.blmap")}},PortraitView::center)) {
        for (int width : {140,192}) for (int height : {44,60,72,96}) for (char weight : {'S','M','L'}) {
            const auto key = iconKey(width,height,weight);
            if (resources.contains(key)) icons.emplace(key,resources.at(key));
        }
        active = std::make_unique<Preview>(library.load(0,1),maps,std::string(driverStem(0)));
    }

    static std::string iconKey(int width, int height, char weight) {
        return "parameter/IconParam_" + std::to_string(width) + "_" + std::to_string(height) + "_" + weight + ".bin";
    }

    ~Impl() {
        glDeleteProgram(program);
        glDeleteVertexArrays(1, &vao);
        glDeleteBuffers(1, &buffer);
        glDeleteFramebuffers(1, &target);
        glDeleteRenderbuffers(1, &depth);
        glDeleteTextures(1, &image);
    }

    void init() {
        const PixelTransfer unpack(false);
        program = glCreateProgram();
        attach(program, GL_VERTEX_SHADER, vertexShader);
        attach(program, GL_FRAGMENT_SHADER, fragmentShader);
        glLinkProgram(program);
        GLint ok{};
        glGetProgramiv(program, GL_LINK_STATUS, &ok);
        if (!ok) {
            char message[2048]{};
            glGetProgramInfoLog(program, sizeof(message), nullptr, message);
            throw std::runtime_error(std::string("Driver program failed: ") + message);
        }
        glCreateVertexArrays(1, &vao);
        glCreateBuffers(1, &buffer);
        glVertexArrayVertexBuffer(vao, 0, buffer, 0, sizeof(Projected));
        auto attribute = [&](GLuint index, GLint width, GLuint offset) {
            glEnableVertexArrayAttrib(vao, index);
            glVertexArrayAttribBinding(vao, index, 0);
            glVertexArrayAttribFormat(vao, index, width, GL_FLOAT, GL_FALSE, offset);
        };
        attribute(0, 4, offsetof(Projected, position));
        attribute(1, 4, offsetof(Projected, lighting));
        attribute(2, 2, offsetof(Projected, uv));
        attribute(3, 2, offsetof(Projected, normalUV));

        // Keep the source viewport origin for the exact subpixel rasterization.
        glCreateFramebuffers(1, &target);
        glCreateTextures(GL_TEXTURE_2D, 1, &image);
        glTextureStorage2D(image, 1, GL_RGBA8, x+size, y+size);
        glNamedFramebufferTexture(target, GL_COLOR_ATTACHMENT0, image, 0);
        glCreateRenderbuffers(1, &depth);
        glNamedRenderbufferStorage(depth, GL_DEPTH_COMPONENT32F, x+size, y+size);
        glNamedFramebufferRenderbuffer(target, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
        if (glCheckNamedFramebufferStatus(target, GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            throw std::runtime_error("Incomplete driver framebuffer");

    }

    void begin() {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target);
        glBindVertexArray(vao);
        glUseProgram(program);
        constexpr GLfloat black[4]{}, far = 1.f - 1.f / 16777216.f;
        glClearNamedFramebufferfv(target, GL_COLOR, 0, black);
        glClearNamedFramebufferfv(target, GL_DEPTH, 0, &far);

    }

    Texture pixels(int width, int height, bool blended) {
        const PixelTransfer pack(true);
        Texture texture{width, height, Bytes(std::size_t(width)*height*4)};
        glGetTextureSubImage(image, 0, 304-width/2, 228-height/2, 0, width, height, 1, GL_RGBA, GL_UNSIGNED_BYTE,
                             texture.rgba.size(), texture.rgba.data());
        if (blended) {
            for (unsigned i=0; i<texture.rgba.size(); ++i) {
                if (i%4==3) continue;
                auto& c=texture.rgba[i];
                c=std::uint8_t((c&252)|(c>>6));
            }
        }
        return texture;
    }

    Texture render(State state) {
        const SavedState saved;
        begin();
        const auto scene = active->motion.sample(state);
        auto& preview = *active;
        auto& models = preview.models;
        preview.driver.pose(models.driver.model, light, scene.driver);
        const bool riding = !scene.vehicle.matrices.empty();
        if (riding) preview.vehicle.pose(models.vehicle.model, light, scene.vehicle);
        const auto draw = [&](Pass pass) {
            auto driver = [&] { preview.driver.draw(buffer,models.driver.model,scene.eyeTexture,pass); };
            if (scene.driverFirst) driver();
            if (riding) preview.vehicle.draw(buffer,models.vehicle.model,{},pass);
            if (!scene.driverFirst) driver();
        };
        draw(Pass::opaque);
        draw(Pass::translucent);
        const bool blended = riding && std::any_of(preview.vehicle.surfaces.begin(), preview.vehicle.surfaces.end(),
                                                   [](const auto& item) { return item.blend; });
        if (blended) draw(Pass::alpha);
        return pixels(size,size,blended);
    }

    Texture badge(unsigned id, int width, int height) {
        if (id >= 36 || id%3 != weightClass(active->models.driverId)) return {};
        auto table = icons.find(iconKey(width,height,"SML"[id%3]));
        if (table == icons.end() || table->second.size()!=12*28) return {};
        const skeletal::Reader data{table->second};
        const unsigned entry = 28*(id/3);
        const float scale = data.real(entry);
        if (scale <= 0) return {};
        back::Bone root;
        for (unsigned i=0; i<3; ++i) {
            root.rotation[i] = data.real(entry+4+i*4);
            root.translation[i] = data.real(entry+16+i*4);
        }
        auto world = skeletal::Track({},0,root,1).sample(0).local;
        for (unsigned i=0; i<12; ++i) if (i%4!=3) world[i]*=scale;
        constexpr float z=.9999999403953552f;
        constexpr skeletal::Matrix camera{1,0,0,0,0,1,0,0,0,0,z,-15*z};
        const auto resource = library.load(active->stem,vehicleStem(id)).vehicle;
        const skeletal::Skeleton vehicle(resource.model);
        const auto pose = vehicle.pose(world,camera,[&](unsigned i){
            return skeletal::Track({},0,vehicle.bones[i],1).sample(0);
        });
        const SavedState saved;
        const PixelTransfer unpack(false);
        Mesh mesh;
        mesh.load(resource,nullptr);
        begin();
        mesh.pose(resource.model,light,pose);
        for (const auto pass : {Pass::opaque, Pass::translucent, Pass::alpha}) mesh.draw(buffer,resource.model,{},pass);
        return pixels(width,height,true);
    }
};

Renderer::Renderer(const std::filesystem::path& files, const std::filesystem::path& mod) {
    const MenuResources resources(files, mod, 0x48);
    impl = std::make_unique<Impl>(files,mod,resources);
    impl->init();
}
Renderer::~Renderer() = default;

bool Renderer::select(unsigned driverId, int vehicleId, unsigned costume) {
    if (driverId>=42 || vehicleId < -1 || vehicleId>=36 || costume>9) return false;
    if (vehicleId<0) vehicleId=int(weightClass(driverId));
    if (unsigned(vehicleId%3)!=weightClass(driverId)) return false;
    std::string stem(driverStem(driverId));
    if (costume) stem+="-"+std::to_string(costume);
    if (impl->active->stem==stem && impl->active->models.vehicleId==unsigned(vehicleId)) return true;
    try {
        auto models=impl->library.load(stem,vehicleStem(vehicleId));
        impl->active=std::make_unique<Impl::Preview>(std::move(models),impl->maps,std::move(stem));
        return true;
    } catch (const std::runtime_error&) {
        return false;
    } catch (const std::out_of_range&) {
        return false;
    }
}

back::Vector Renderer::reflectionRow(State state) const {
    const auto& active = *impl->active;
    for (const auto& draw : std::views::reverse(active.models.driver.model.draws)) {
        if (!draw.reflectionMatrix) continue;
        const auto scene = active.motion.sample(state);
        const auto& normal = scene.driver.matrices.at(*draw.reflectionMatrix).normal;
        return {normal[6],normal[7],normal[8]};
    }
    return {0,0,1};
}

Texture Renderer::render(State state) { return impl->render(state); }
Texture Renderer::badge(unsigned vehicleId,int width,int height) { return impl->badge(vehicleId,width,height); }

}  // namespace native::driver
