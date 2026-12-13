#include "back_renderer.hpp"
#include "../subframes/capture.hpp"

#include "back_motion.hpp"
#include "menu_resources.hpp"

#define GL_GLEXT_PROTOTYPES
#include <GL/glcorearb.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <stdexcept>
#include <string>

namespace native::back {
namespace {

constexpr auto vertexSource = R"(#version 450
layout(location=0) uniform int finish;
layout(location=0) in vec4 clip;
layout(location=1) in vec4 lit;
layout(location=2) in vec2 primary;
layout(location=3) in vec2 secondary;
out vec4 lighting;
out vec2 uv;
out vec2 reflection;
void main() {
    if (finish == 11) {
        vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
        gl_Position = vec4(2.0 * p - 1.0, 0.0, 1.0);
    } else {
        gl_Position = clip;
    }
    lighting = lit;
    uv = primary;
    reflection = secondary;
}
)";

enum Finish { printed, trophyMetal, painted, watchMetal, watchStar, glass, pole, darkCloth, balloon, coin, composite, resolve };

constexpr auto fragmentSource = R"(#version 450
layout(binding=0) uniform sampler2D surface;
layout(binding=1) uniform sampler2D environment;
layout(location=0) uniform int finish;
layout(location=1) uniform ivec4 tint[3];
layout(location=4) uniform int amount;
in vec4 lighting;
in vec2 uv;
in vec2 reflection;
out vec4 color;

ivec4 channels(vec4 value) {
    return ivec4(round(clamp(value,0.0,1.0) * 255.0));
}
ivec4 pigment(sampler2D image, vec2 coords) {
    vec2 size = textureSize(image, 0);
    return channels(texture(image, (coords * size) / size));
}
// Multipliers cover both endpoints exactly. Keep the rounding at each
// material layer, including the bright glass and coin before saturation.
ivec4 scale(ivec4 value, ivec4 factor) {
    return (value * (factor + (factor >> 7)) + 128) >> 8;
}
ivec4 saturate(ivec4 value) {
    return clamp(value, 0, 255);
}
void main() {
    if (finish == 11) {
        ivec4 value = channels(texelFetch(surface, ivec2(gl_FragCoord.xy), 0));
        color = vec4((value & 252) | (value >> 6)) / 255.0;
        return;
    }
    ivec4 light = channels(lighting);
    if (finish == 2) {
        color = vec4(light) / 255.0;
        return;
    }
    ivec4 base = pigment(surface, uv);
    ivec4 result;
    if (finish == 10) {
        result = scale(ivec4(100,100,100,255), base);
        result.a = scale(result, ivec4(amount)).a;
    } else if (finish == 1 || finish == 9) {
        ivec4 metal = pigment(environment, reflection);
        ivec4 under = finish == 1 ? ivec4(tint[0].rgb,amount) : ivec4(amount);
        ivec4 mixed = scale(base,under) + metal + scale(-metal, ivec4(amount));
        if (finish == 1) {
            mixed.rgb -= 128;
            result = scale(saturate(mixed),light);
        } else {
            mixed = saturate(mixed);
            result = scale(mixed,light);
            result.rgb = (tint[2].rgb - 128) * 2 + scale(mixed * 2,light).rgb;
        }
    } else if (finish == 3 || finish == 4 || finish == 5) {
        ivec4 body = light;
        if (finish != 4) {
            int shine = finish == 5 ? 2 : 1;
            body = saturate(base * shine + scale(ivec4(tint[2].a * shine), light));
        }
        int coverage = finish == 5 ? 0 : scale(base, ivec4(128)).a;
        result = body + scale(base, ivec4(coverage));
        result.a = amount;
    } else if (finish == 6) {
        result = light + scale(tint[1] - light, base);
        result.a = light.a;
    } else if (finish == 7) {
        result = scale(light,scale(base,tint[0]));
        result.a = scale(base, light).a;
    } else if (finish == 8) {
        ivec4 metal = saturate(scale(tint[0],light) + scale(base,tint[1]));
        result = tint[2] + scale(light, metal);
        result.a = light.a;
    } else {
        result = scale(base, light);
    }
    color = vec4(saturate(result)) / 255.0;
}
)";

Finish finishOf(Backdrop kind, const Material& material) {
    if (material.name == "lambert29") return balloon;
    if (material.name == "lambert30") return coin;
    if (material.name == "flag_black") return darkCloth;
    if (material.name == "stopwatch_gallass") return glass;
    if (material.name == "star_mat") return watchStar;
    if (material.name == "body" && kind == Backdrop::flag) return pole;
    if (material.name == "body" || material.name == "body2_1") return watchMetal;
    if (material.samplers.empty()) return painted;
    if (kind == Backdrop::trophy && material.stageCount == 3) return trophyMetal;
    return printed;
}

float dot(Vector a, Vector b) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

Vector normalized(Vector v) {
    const float length = std::sqrt(dot(v, v));
    if (length > 0) for (float& n : v) n /= length;
    return v;
}

struct Lighting {
    Vector direction{}, color{};
    std::array<int,3> ambient{};

    explicit Lighting(const Bytes& bytes) {
        auto word = [&](unsigned i) {
            return std::uint32_t(bytes.at(i)) << 24 | std::uint32_t(bytes.at(i+1)) << 16 |
                   std::uint32_t(bytes.at(i+2)) << 8 | bytes.at(i+3);
        };
        auto scalar = [&](unsigned i) {
            const float v = std::bit_cast<float>(word(i));
            if (!std::isfinite(v)) throw std::runtime_error("Invalid Single Player light");
            return v;
        };
        // The four backdrop materials all use diffuse source zero, in eye space.
        constexpr unsigned light = 0x28;
        if (bytes.size() < light || word(0) != 0x4c474854 || word(4) != bytes.size() ||
            bytes[8] != 2 || word(light) != 0x4c4f424a || word(light+4) != 0x50 ||
            bytes.at(light+0x12) != 2)
            throw std::runtime_error("Invalid Single Player lighting resource");
        const unsigned count = word(0x10) >> 16;
        const unsigned ambientTable = light + count * 0x50;
        for (unsigned i = 0; i < 3; ++i) {
            direction[i] = scalar(light+0x18+4*i) - scalar(light+0x24+4*i);
            color[i] = int(std::clamp(bytes.at(light+0x34+i) * scalar(light+0x30),0.f,255.f)) / 255.f;
            ambient[i] = bytes.at(ambientTable+i);
        }
        const float length = std::sqrt(dot(direction, direction));
        if (!(length > 0)) throw std::runtime_error("Invalid Single Player light direction");
        const float inverse = 1.f / length;
        for (float& n : direction) n = n * inverse * 1.e10f;
    }

    std::array<float,4> shade(const Channel& channel, const Vertex& vertex, const Transform& transform) const {
        const Vector point = transform.eye(vertex.position);
        Vector source = direction;
        for (int i = 0; i < 3; ++i) source[i] -= point[i];
        const float diffuse = std::max(0.f, dot(normalized(source),transform.direction(vertex.normal)));
        std::array<float,4> lit{};
        const auto& pigment = (channel.colorControl & 1) ? vertex.color : channel.material;
        for (int i = 0; i < 3; ++i) {
            const int level = (ambient[i] * channel.ambient[i] + 127) / 255;
            const float light = std::min(1.f, level / 255.f + color[i] * diffuse);
            lit[i] = (pigment[i]/255.f) * light;
        }
        lit[3] = ((channel.alphaControl & 1) ? vertex.color[3] : channel.material[3]) / 255.f;
        return lit;
    }
};

struct Mapping {
    bool environment{};
    float xx{}, xy{}, x{}, yx{}, yy{}, y{};

    explicit Mapping(const Sampler& sampler) : environment(sampler.mapping == 1) {
        if (!environment) return;
        auto [sine, cosine] = sincosDegrees(sampler.rotation);
        const float s = sampler.scaleS, t = sampler.scaleT;
        xx = (s * cosine) * .5f;
        xy = (s * sine) * -.5f;
        yx = (t * sine) * -.5f;
        yy = (t * cosine) * -.5f;
        // Compose the centered rotation with the normal-to-UV matrix.
        // The intermediate translations affect rounding on the watch glass.
        const float dx = s * (.5f - .5f * (sine + cosine) - sampler.translateS);
        const float dy = 1.f + t * (-.5f - .5f * (cosine - sine) + sampler.translateT);
        x = (xx - xy) + dx;
        y = (yx - yy) + dy;
    }

    std::array<float,2> operator()(const Vertex& v, Vector row = {0,0,1}) const {
        if (!environment) return v.uv;
        const auto n = normalized({v.normal[0], v.normal[1], dot(row,v.normal)});
        return {xx * n[0] + xy * n[1] + x, yx * n[0] + yy * n[1] + y};
    }
};

struct Projected {
    std::array<float,4> position, lighting;
    std::array<float,2> uv, reflection;
};

GLint integer(GLenum key) {
    GLint result{};
    glGetIntegerv(key, &result);
    return result;
}

void setEnabled(GLenum cap, bool value) {
    if (value) glEnable(cap);
    else glDisable(cap);
}

// The section renderer resumes immediately after this nested draw.
struct SavedState {
    GLint program = integer(GL_CURRENT_PROGRAM), vertices = integer(GL_VERTEX_ARRAY_BINDING);
    GLint target = integer(GL_DRAW_FRAMEBUFFER_BINDING), active = integer(GL_ACTIVE_TEXTURE);
    GLint front = integer(GL_FRONT_FACE), cull = integer(GL_CULL_FACE_MODE);
    GLint depth = integer(GL_DEPTH_FUNC), write = integer(GL_DEPTH_WRITEMASK);
    GLint origin = integer(GL_CLIP_ORIGIN), mode = integer(GL_CLIP_DEPTH_MODE);
    GLboolean blend = glIsEnabledi(GL_BLEND, 0), scissor = glIsEnabledi(GL_SCISSOR_TEST, 0);
    static constexpr GLenum caps[] = {GL_DEPTH_TEST, GL_CULL_FACE, GL_DITHER, GL_STENCIL_TEST,
                                       GL_COLOR_LOGIC_OP, GL_RASTERIZER_DISCARD, GL_POLYGON_OFFSET_FILL};
    static constexpr GLenum blendKeys[] = {GL_BLEND_SRC_RGB, GL_BLEND_DST_RGB, GL_BLEND_SRC_ALPHA,
                                            GL_BLEND_DST_ALPHA, GL_BLEND_EQUATION_RGB, GL_BLEND_EQUATION_ALPHA};
    GLboolean enabled[std::size(caps)]{}, mask[4]{};
    GLint equation[std::size(blendKeys)]{}, textures[2]{}, samplers[2]{};
    GLfloat viewport[4]{};
    GLdouble range[2]{};

    SavedState() {
        glGetFloati_v(GL_VIEWPORT, 0, viewport);
        glGetDoublei_v(GL_DEPTH_RANGE, 0, range);
        glGetBooleani_v(GL_COLOR_WRITEMASK, 0, mask);
        for (unsigned i = 0; i < 2; ++i) {
            glGetIntegeri_v(GL_TEXTURE_BINDING_2D, i, &textures[i]);
            glGetIntegeri_v(GL_SAMPLER_BINDING, i, &samplers[i]);
            glBindSampler(i, 0);
        }
        for (unsigned i = 0; i < std::size(blendKeys); ++i) glGetIntegeri_v(blendKeys[i], 0, &equation[i]);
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
        for (unsigned i = 0; i < 2; ++i) {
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
        glBlendFuncSeparatei(0, equation[0], equation[1], equation[2], equation[3]);
        glBlendEquationSeparatei(0, equation[4], equation[5]);
        glColorMaski(0, mask[0], mask[1], mask[2], mask[3]);
        if (blend) glEnablei(GL_BLEND, 0); else glDisablei(GL_BLEND, 0);
        if (scissor) glEnablei(GL_SCISSOR_TEST, 0);
        for (unsigned i = 0; i < std::size(caps); ++i) setEnabled(caps[i], enabled[i]);
    }
};

struct UnpackState {
    GLint buffer = integer(GL_PIXEL_UNPACK_BUFFER_BINDING);
    static constexpr GLenum keys[] = {GL_UNPACK_ALIGNMENT, GL_UNPACK_ROW_LENGTH, GL_UNPACK_SKIP_ROWS,
                                       GL_UNPACK_SKIP_PIXELS};
    GLint values[std::size(keys)]{};
    UnpackState() {
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        for (unsigned i = 0; i < std::size(keys); ++i) {
            values[i] = integer(keys[i]);
            glPixelStorei(keys[i], i == 0 ? 1 : 0);
        }
    }
    ~UnpackState() {
        for (unsigned i = 0; i < std::size(keys); ++i) glPixelStorei(keys[i], values[i]);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, buffer);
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
        throw std::runtime_error(std::string("Backdrop shader failed: ") + message);
    }
    glAttachShader(program, shader);
    glDeleteShader(shader);
}

void textureStorage(GLuint texture, int width, int height, unsigned wrapS = 0, unsigned wrapT = 0) {
    constexpr GLenum wrap[] = {GL_CLAMP_TO_EDGE, GL_REPEAT, GL_MIRRORED_REPEAT};
    glTextureStorage2D(texture, 1, GL_RGBA8, width, height);
    glTextureParameteri(texture, GL_TEXTURE_WRAP_S, wrap[wrapS]);
    glTextureParameteri(texture, GL_TEXTURE_WRAP_T, wrap[wrapT]);
    glTextureParameteri(texture, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTextureParameteri(texture, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
}

struct Surface {
    Finish finish{};
    std::array<GLuint,2> textures{};
    std::vector<Mapping> mappings;
};

struct Item {
    Model model;
    Motion motion;
    std::vector<Surface> surfaces;
    std::vector<Projected> projected;
    Vector reflectionRow{0,0,1};

    explicit Item(const Bytes& bytes) : model(loadModel(bytes)), motion(bytes, model) {
        for (const auto& material : model.materials) {
            auto& surface = surfaces.emplace_back();
            surface.finish = finishOf(motion.kind(), material);
            for (const auto& sampler : material.samplers) surface.mappings.emplace_back(sampler);
        }
        for (const auto& draw : model.draws) {
            const auto& surface = surfaces.at(draw.material);
            for (const Vertex& vertex : draw.triangles) {
                auto& out = projected.emplace_back();
                if (!surface.mappings.empty()) out.uv = surface.mappings.front()(vertex);
                if (surface.mappings.size() > 1) out.reflection = surface.mappings[1](vertex);
            }
        }
    }

    void upload() {
        for (std::size_t i = 0; i < model.materials.size(); ++i) {
            for (const auto& sampler : model.materials[i].samplers) {
                auto& texture = surfaces[i].textures.at(sampler.unit);
                const auto& src = model.textures.at(sampler.name).at(0);
                glCreateTextures(GL_TEXTURE_2D, 1, &texture);
                textureStorage(texture, src.width, src.height, sampler.wrapS, sampler.wrapT);
                glTextureSubImage2D(texture, 0, 0, 0, src.width, src.height, GL_RGBA, GL_UNSIGNED_BYTE, src.rgba.data());
            }
        }
        model.textures.clear();
    }
    ~Item() {
        for (const auto& surface : surfaces) glDeleteTextures(2, surface.textures.data());
    }

    void pose(const Lighting& light, const Pose& pose, Vector row) {
        auto out = projected.begin();
        for (const auto& draw : model.draws) {
            const Channel& channel = model.materials[draw.material].channels[0];
            const auto& mappings = surfaces[draw.material].mappings;
            for (const auto& vertex : draw.triangles) {
                const auto& transform = pose.matrices.at(vertex.matrix);
                if (row != reflectionRow) {
                    if (!mappings.empty() && mappings[0].environment) out->uv = mappings[0](vertex,row);
                    if (mappings.size() > 1 && mappings[1].environment) out->reflection = mappings[1](vertex,row);
                }
                out->position = transform.project(vertex.position);
                out->lighting = light.shade(channel,vertex,transform);
                ++out;
            }
        }
        reflectionRow = row;
    }
};

// The 608 by 456 backdrop pane is horizontally compressed for widescreen.
constexpr Projected corner(float x, float y, float u, float v) {
    return {{x,y,0,1}, {1,1,1,1}, {u,v}, {}};
}
constexpr auto topLeft = corner(-.494230747f, -1.00000012f, 0, 0);
constexpr auto topRight = corner(.894230843f, -1.00000012f, 1, 0);
constexpr auto bottomRight = corner(.894230843f, .727272868f, 1, 1);
constexpr auto bottomLeft = corner(-.494230747f, .727272868f, 0, 1);
constexpr std::array pane{topLeft, topRight, bottomRight, topLeft, bottomRight, bottomLeft};

}  // namespace

struct BackRenderer::Impl {
    Lighting lighting;
    std::array<std::unique_ptr<Item>,4> items;
    GLuint program{}, vao{}, buffer{}, framebuffer{}, image{}, depth{};

    Impl(const std::filesystem::path& files, const std::filesystem::path& mod)
        : lighting(MenuResources(files, mod, 0x48).at("parameter/default.blight")) {
        const auto archive = loadArchive(files / "Scene/Model/BackModel.szs");
        constexpr std::array resources{"trophy_kinoko.brres","stop_watch.brres","flag.brres","baloon.brres"};
        for (unsigned i = 0; i < items.size(); ++i)
            items[i] = std::make_unique<Item>(archive.at(resources[i]));
    }
    ~Impl() {
        glDeleteProgram(program);
        glDeleteVertexArrays(1, &vao);
        glDeleteBuffers(1, &buffer);
        glDeleteFramebuffers(1, &framebuffer);
        glDeleteRenderbuffers(1, &depth);
        glDeleteTextures(1, &image);
    }

    void init() {
        const UnpackState unpack;
        program = glCreateProgram();
        attach(program, GL_VERTEX_SHADER, vertexSource);
        attach(program, GL_FRAGMENT_SHADER, fragmentSource);
        glLinkProgram(program);
        GLint ok{};
        glGetProgramiv(program, GL_LINK_STATUS, &ok);
        if (!ok) {
            char message[2048]{};
            glGetProgramInfoLog(program, sizeof(message), nullptr, message);
            throw std::runtime_error(std::string("Backdrop program failed: ") + message);
        }
        glCreateVertexArrays(1, &vao);
        glCreateBuffers(1, &buffer);
        glVertexArrayVertexBuffer(vao, 0, buffer, 0, sizeof(Projected));
        auto attribute = [&](GLuint index, GLint size, GLuint offset) {
            glEnableVertexArrayAttrib(vao, index);
            glVertexArrayAttribBinding(vao, index, 0);
            glVertexArrayAttribFormat(vao, index, size, GL_FLOAT, GL_FALSE, offset);
        };
        attribute(0, 4, offsetof(Projected,position));
        attribute(1, 4, offsetof(Projected,lighting));
        attribute(2, 2, offsetof(Projected,uv));
        attribute(3, 2, offsetof(Projected,reflection));

        glCreateFramebuffers(1, &framebuffer);
        glCreateTextures(GL_TEXTURE_2D, 1, &image);
        textureStorage(image, 608, 456);
        glNamedFramebufferTexture(framebuffer, GL_COLOR_ATTACHMENT0, image, 0);
        glCreateRenderbuffers(1, &depth);
        glNamedRenderbufferStorage(depth, GL_DEPTH_COMPONENT32F, 608, 456);
        glNamedFramebufferRenderbuffer(framebuffer, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
        if (glCheckNamedFramebufferStatus(framebuffer, GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            throw std::runtime_error("Incomplete backdrop framebuffer");
        for (auto& item : items) item->upload();
    }

    void draw(Item& item, unsigned alpha) const {
        const SavedState state;
        glBindVertexArray(vao);
        glUseProgram(program);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);
        constexpr GLfloat clear[4]{}, far = 1.f - 1.f / 16777216.f;
        glClearNamedFramebufferfv(framebuffer, GL_COLOR, 0, clear);
        glClearNamedFramebufferfv(framebuffer, GL_DEPTH, 0, &far);
        glNamedBufferData(buffer, item.projected.size() * sizeof(Projected), item.projected.data(), GL_STREAM_DRAW);
        unsigned first = 0;
        for (const auto& draw : item.model.draws) {
            const auto& material = item.model.materials[draw.material];
            const auto& surface = item.surfaces[draw.material];
            glUniform1i(0, surface.finish);
            glUniform4iv(1, 3, material.registers.front().data());
            glUniform1i(4, material.konst[3][3]);
            for (unsigned i = 0; i < surface.textures.size(); ++i)
                if (surface.textures[i]) glBindTextureUnit(i, surface.textures[i]);
            setEnabled(GL_CULL_FACE, material.cull != 0);
            if (draw.translucent) {
                // Glass changes pigment only. Preserve the opaque silhouette under it.
                glDepthMask(GL_FALSE);
                glEnablei(GL_BLEND, 0);
                glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
            }
            glDrawArrays(GL_TRIANGLES, first, draw.triangles.size());
            first += draw.triangles.size();
        }

        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glDisablei(GL_BLEND, 0);
        glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        // Resolve to six bits after blending. Each invocation reads exactly
        // the pixel it writes, once, before the pane filters adjacent pixels.
        glTextureBarrier();
        glBindTextureUnit(0, image);
        glUniform1i(0, resolve);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, state.target);
        glEnablei(GL_BLEND, 0);
        glUniform1i(0, composite);
        glUniform1i(4, alpha);
        glNamedBufferData(buffer, sizeof(pane), pane.data(), GL_STREAM_DRAW);
        glDrawArrays(GL_TRIANGLES, 0, pane.size());
    }
};

BackRenderer::BackRenderer(const std::filesystem::path& files, const std::filesystem::path& mod)
    : impl(std::make_unique<Impl>(files, mod)) {
    impl->init();
}
BackRenderer::~BackRenderer() = default;

void BackRenderer::draw(unsigned tick, int model, unsigned alpha, float fraction, Vector reflection) {
    if (auto* frame = subframes::recording) {
        frame->model = this;
        frame->pose = {model, tick, alpha, reflection};
        return;
    }
    auto& item = *impl->items.at(model);
    item.pose(impl->lighting, item.motion.sample(tick, fraction), reflection);
    impl->draw(item, std::min(255u, alpha));
}

void BackSelection::advance(int requested) {
    if (requested < 0 || requested > 3) throw std::out_of_range("Invalid backdrop selection");
    ++tick;
    if (requested == model) {
        alpha = std::min(255u, alpha + 50);
    } else if (alpha > 50) {
        alpha -= 50;
    } else {
        model = requested;
        tick = 0;
        alpha = 0;
    }
}

}  // namespace native::back
