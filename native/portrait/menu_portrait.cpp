#include "menu_portrait.hpp"

#include "portrait_light.hpp"
#include "portrait_mesh.hpp"

#define GL_GLEXT_PROTOTYPES
#include <GL/glcorearb.h>

#include <array>
#include <cstddef>
#include <span>
#include <stdexcept>
#include <string>

namespace native {
namespace portrait {
namespace {

// The shader composes features, shades the posed model, then resolves 2x2 samples.
enum Material { brows, eyes, mouth, skin, hair, face, clothing, shirt, features, outline, resolve };

constexpr auto vertexShader = R"(#version 450
layout(location = 0) in vec3 position;
layout(location = 1) in vec4 light;
layout(location = 2) in vec2 uv;
layout(location = 3) in vec2 normalUV;
layout(location = 0) uniform int material;
const int resolve = 10;
out vec4 lighting;
out vec2 baseUV;
out vec2 reflectionUV;
void main() {
    lighting = light;
    baseUV = uv;
    reflectionUV = normalUV;
    if (material == resolve) {
        vec2 corner = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
        gl_Position = vec4(corner * 2.0 - 1.0, 0, 1);
    } else {
        gl_Position = vec4(position, 1);
    }
}
)";

constexpr auto fragmentShader = R"(#version 450
layout(location = 0) uniform int material;
layout(binding = 0) uniform sampler2D surface;
layout(binding = 1) uniform sampler2D diffuseMap;
layout(binding = 2) uniform sampler2D specularMap;
in vec4 lighting;
in vec2 baseUV;
in vec2 reflectionUV;
out vec4 color;

layout(location = 1) uniform ivec3 skinColor;
layout(location = 2) uniform ivec3 hairColor;
layout(location = 3) uniform ivec3 eyeColor;
layout(location = 4) uniform ivec3 shirtColor;

const int brows = 0, eyes = 1, mouth = 2, skin = 3, hair = 4, face = 5;
const int clothing = 6, shirt = 7, features = 8, outline = 9, resolve = 10;

ivec4 channels(vec4 v) {
    return ivec4(round(clamp(v, 0.0, 1.0) * 255.0));
}

// Each material stage rounds independently. Expanding the multiplier to
// 0..256 keeps both endpoints exact.
ivec3 scale(ivec3 rgb, ivec3 factor) {
    return (rgb * (factor + (factor >> 7)) + 128) >> 8;
}

void main() {
    if (material == resolve) {
        ivec2 p = 2 * ivec2(gl_FragCoord.xy);
        precise vec4 sum = texelFetch(surface, p, 0)
                         + texelFetch(surface, p + ivec2(1,0), 0)
                         + texelFetch(surface, p + ivec2(0,1), 0)
                         + texelFetch(surface, p + ivec2(1,1), 0);
        color = sum * 0.25;
        return;
    }
    vec2 size = textureSize(surface, 0);
    ivec4 base = channels(texture(surface, (baseUV * size) / size));
    if (material >= brows && material <= mouth) {
        if (base.a == 0) discard;
        ivec3 pigment = hairColor;
        if (material == eyes) pigment = scale(eyeColor, ivec3(base.b)) + base.g;
        if (material == mouth) pigment = scale(ivec3(190,78,38), ivec3(base.r))
                                    + scale(ivec3(113,42,4), ivec3(base.g)) + base.b;
        color = vec4(pigment, base.a) / 255.0;
        return;
    }

    if (material == skin) base = ivec4(skinColor, 255);
    if (material == hair) base = ivec4(hairColor, 255);
    if (material == face) base = ivec4(skinColor + scale(base.rab - skinColor, ivec3(base.g)), 255);
    if (material == clothing && base.a < 128) discard;
    if (material == outline) base.rgb = ivec3(0);
    if (material >= features && base.a == 0) discard;

    ivec4 lit = channels(lighting);
    ivec3 diffuse = channels(texture(diffuseMap, reflectionUV)).rgb;
    ivec3 specular = channels(texture(specularMap, reflectionUV)).rgb;
    ivec3 light = min(ivec3(255), lit.rgb + scale(diffuse, lit.aaa));
    ivec3 rgb = scale(base.rgb, light);
    if (material == shirt) rgb = scale(shirtColor, rgb);
    rgb += scale(specular, (material == clothing || material == shirt) ? base.aaa : lit.aaa);
    color = vec4(min(ivec3(255), rgb), base.a) / 255.0;
}
)";

GLint value(GLenum name) {
    GLint result = 0;
    glGetIntegerv(name, &result);
    return result;
}

void setEnabled(GLenum cap, bool on) {
    if (on)
        glEnable(cap);
    else
        glDisable(cap);
}

// The menu can create portraits between two of its own draws. Only the
// first viewport, color attachment and three texture units are needed.
struct SavedState {
    GLint program = value(GL_CURRENT_PROGRAM), vertexArray = value(GL_VERTEX_ARRAY_BINDING);
    GLint framebuffer = value(GL_DRAW_FRAMEBUFFER_BINDING), active = value(GL_ACTIVE_TEXTURE);
    GLint pack = value(GL_PIXEL_PACK_BUFFER_BINDING), unpack = value(GL_PIXEL_UNPACK_BUFFER_BINDING);
    GLint clipOrigin = value(GL_CLIP_ORIGIN), clipDepth = value(GL_CLIP_DEPTH_MODE);
    GLint front = value(GL_FRONT_FACE), cull = value(GL_CULL_FACE_MODE), depth = value(GL_DEPTH_FUNC);
    GLint depthMask = value(GL_DEPTH_WRITEMASK);
    GLboolean blend = glIsEnabledi(GL_BLEND, 0), scissor = glIsEnabledi(GL_SCISSOR_TEST, 0);
    GLint polygon[2]{}, scissorBox[4]{};
    GLfloat viewport[4]{};
    GLdouble depthRange[2]{};
    GLboolean mask[4]{};
    GLint textures[3]{}, samplers[3]{};
    static constexpr GLenum caps[] = {GL_DITHER,
                                      GL_DEPTH_TEST,
                                      GL_CULL_FACE,
                                      GL_STENCIL_TEST,
                                      GL_RASTERIZER_DISCARD,
                                      GL_COLOR_LOGIC_OP,
                                      GL_POLYGON_OFFSET_FILL,
                                      GL_SAMPLE_ALPHA_TO_COVERAGE,
                                      GL_SAMPLE_ALPHA_TO_ONE,
                                      GL_SAMPLE_COVERAGE,
                                      GL_SAMPLE_MASK};
    static constexpr GLenum blendNames[] = {GL_BLEND_SRC_RGB,   GL_BLEND_DST_RGB,      GL_BLEND_SRC_ALPHA,
                                            GL_BLEND_DST_ALPHA, GL_BLEND_EQUATION_RGB, GL_BLEND_EQUATION_ALPHA};
    static constexpr GLenum storeNames[] = {GL_PACK_ALIGNMENT,   GL_PACK_ROW_LENGTH,   GL_PACK_SKIP_ROWS,
                                            GL_PACK_SKIP_PIXELS, GL_UNPACK_ALIGNMENT,  GL_UNPACK_ROW_LENGTH,
                                            GL_UNPACK_SKIP_ROWS, GL_UNPACK_SKIP_PIXELS};
    GLboolean enabled[std::size(caps)]{};
    GLint factors[std::size(blendNames)]{}, stores[std::size(storeNames)]{};

    SavedState() {
        glGetIntegerv(GL_POLYGON_MODE, polygon);
        glGetIntegeri_v(GL_SCISSOR_BOX, 0, scissorBox);
        glGetFloati_v(GL_VIEWPORT, 0, viewport);
        glGetDoublei_v(GL_DEPTH_RANGE, 0, depthRange);
        glGetBooleani_v(GL_COLOR_WRITEMASK, 0, mask);
        for (GLuint i = 0; i < 3; i++) {
            glGetIntegeri_v(GL_TEXTURE_BINDING_2D, i, &textures[i]);
            glGetIntegeri_v(GL_SAMPLER_BINDING, i, &samplers[i]);
            glBindSampler(i, 0);
        }
        for (std::size_t i = 0; i < std::size(blendNames); i++) glGetIntegeri_v(blendNames[i], 0, &factors[i]);
        for (std::size_t i = 0; i < std::size(caps); i++) {
            enabled[i] = glIsEnabled(caps[i]);
            glDisable(caps[i]);
        }
        for (std::size_t i = 0; i < std::size(storeNames); i++) {
            stores[i] = value(storeNames[i]);
            const auto name = storeNames[i];
            glPixelStorei(name, name == GL_PACK_ALIGNMENT || name == GL_UNPACK_ALIGNMENT ? 1 : 0);
        }
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        // A caller may have a zero-area scissor on a surfaceless context.
        glEnablei(GL_SCISSOR_TEST, 0);
        glScissorIndexed(0, 0, 0, 640, 528);
        glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
        glDepthRangeIndexed(0, 0, 1);
        glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
        glFrontFace(GL_CCW);
        glCullFace(GL_BACK);
        glEnable(GL_CULL_FACE);
        glDepthFunc(GL_LEQUAL);
        glDepthMask(GL_TRUE);
        glBlendEquationi(0, GL_FUNC_ADD);
        glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    }
    ~SavedState() {
        glUseProgram(program);
        glBindVertexArray(vertexArray);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);
        for (GLuint i = 0; i < 3; i++) {
            glActiveTexture(GL_TEXTURE0 + i);
            glBindTexture(GL_TEXTURE_2D, textures[i]);
            glBindSampler(i, samplers[i]);
        }
        glActiveTexture(active);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, pack);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, unpack);
        for (std::size_t i = 0; i < std::size(storeNames); i++) glPixelStorei(storeNames[i], stores[i]);
        glClipControl(clipOrigin, clipDepth);
        glViewportIndexedfv(0, viewport);
        glDepthRangeIndexed(0, depthRange[0], depthRange[1]);
        if (polygon[0] == polygon[1])
            glPolygonMode(GL_FRONT_AND_BACK, polygon[0]);
        else {
            glPolygonMode(GL_FRONT, polygon[0]);
            glPolygonMode(GL_BACK, polygon[1]);
        }
        glFrontFace(front);
        glCullFace(cull);
        glDepthFunc(depth);
        glDepthMask(depthMask);
        glBlendFuncSeparatei(0, factors[0], factors[1], factors[2], factors[3]);
        glBlendEquationSeparatei(0, factors[4], factors[5]);
        glColorMaski(0, mask[0], mask[1], mask[2], mask[3]);
        if (blend)
            glEnablei(GL_BLEND, 0);
        else
            glDisablei(GL_BLEND, 0);
        glScissorIndexedv(0, scissorBox);
        if (scissor)
            glEnablei(GL_SCISSOR_TEST, 0);
        else
            glDisablei(GL_SCISSOR_TEST, 0);
        for (std::size_t i = 0; i < std::size(caps); i++) setEnabled(caps[i], enabled[i]);
    }
};

void attach(GLuint program, GLenum stage, const char* source) {
    const auto shader = glCreateShader(stage);
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048]{};
        glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
        glDeleteShader(shader);
        throw std::runtime_error(std::string("Portrait shader failed: ") + log);
    }
    glAttachShader(program, shader);
    glDeleteShader(shader);
}

struct Renderer {
    enum Slot {
        browMap,
        eyeMap,
        mouthMap,
        maskMap,
        skinMap,
        noseMap,
        clothMap,
        diffuseMap,
        specularMap,
        posedMap,
        resultMap,
        count
    };
    GLuint textures[count]{};
    GLuint program = glCreateProgram(), vertices{}, array{}, framebuffer{}, depth{};

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;
    Renderer() {
        glCreateTextures(GL_TEXTURE_2D, count, textures);
        glCreateVertexArrays(1, &array);
        glCreateBuffers(1, &vertices);
        glCreateFramebuffers(1, &framebuffer);
        glCreateRenderbuffers(1, &depth);
    }
    ~Renderer() {
        glDeleteRenderbuffers(1, &depth);
        glDeleteFramebuffers(1, &framebuffer);
        glDeleteBuffers(1, &vertices);
        glDeleteVertexArrays(1, &array);
        glDeleteTextures(count, textures);
        glDeleteProgram(program);
    }

    void setup(const Profile& profile) {
        attach(program, GL_VERTEX_SHADER, vertexShader);
        attach(program, GL_FRAGMENT_SHADER, fragmentShader);
        glLinkProgram(program);
        GLint ok = 0;
        glGetProgramiv(program, GL_LINK_STATUS, &ok);
        if (!ok) {
            char log[2048]{};
            glGetProgramInfoLog(program, sizeof(log), nullptr, log);
            throw std::runtime_error(std::string("Portrait shader link failed: ") + log);
        }
        glUseProgram(program);
        glUniform3iv(1, 1, profile.skinColor.data());
        glUniform3iv(2, 1, profile.hairColor.data());
        glUniform3iv(3, 1, profile.eyeColor.data());
        glUniform3iv(4, 1, profile.shirtColor.data());
        glBindVertexArray(array);
        glVertexArrayVertexBuffer(array, 0, vertices, 0, sizeof(Vertex));
        auto attribute = [&](GLuint id, GLint width, GLuint offset) {
            glEnableVertexArrayAttrib(array, id);
            glVertexArrayAttribBinding(array, id, 0);
            glVertexArrayAttribFormat(array, id, width, GL_FLOAT, GL_FALSE, offset);
        };
        attribute(0, 3, offsetof(Vertex, x));
        attribute(1, 4, offsetof(Vertex, r));
        attribute(2, 2, offsetof(Vertex, u));
        attribute(3, 2, offsetof(Vertex, s));
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);
        glViewportIndexedf(0, 0, 0, 640, 528);
    }

    void allocate(Slot slot, int width, int height, int levels = 1) {
        const auto id = textures[slot];
        glTextureStorage2D(id, levels, GL_RGBA8, width, height);
        glTextureParameteri(id, GL_TEXTURE_MIN_FILTER, levels == 1 ? GL_LINEAR : GL_LINEAR_MIPMAP_LINEAR);
        glTextureParameteri(id, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTextureParameteri(id, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTextureParameteri(id, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    void upload(Slot slot, const Texture& image, int levels = 1, int level = 0) {
        if (level == 0) allocate(slot, image.width, image.height, levels);
        glTextureSubImage2D(textures[slot], level, 0, 0, image.width, image.height, GL_RGBA, GL_UNSIGNED_BYTE,
                            image.rgba.data());
    }
    void target(Slot slot, int side, bool withDepth = false) {
        allocate(slot, side, side);
        glNamedFramebufferTexture(framebuffer, GL_COLOR_ATTACHMENT0, textures[slot], 0);
        if (withDepth) glNamedRenderbufferStorage(depth, GL_DEPTH_COMPONENT32F, side, side);
        glNamedFramebufferRenderbuffer(framebuffer, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, withDepth ? depth : 0);
        if (glCheckNamedFramebufferStatus(framebuffer, GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            throw std::runtime_error("Incomplete portrait render target");
        constexpr GLfloat empty[4]{}, far = 1;
        glClearNamedFramebufferfv(framebuffer, GL_COLOR, 0, empty);
        if (withDepth) glClearNamedFramebufferfv(framebuffer, GL_DEPTH, 0, &far);
    }
    void draw(Material material, Slot map, std::span<const Vertex> triangleList) {
        glBindTextureUnit(0, textures[map]);
        glUniform1i(0, material);
        glNamedBufferData(vertices, triangleList.size_bytes(), triangleList.data(), GL_STREAM_DRAW);
        glDrawArrays(GL_TRIANGLES, 0, triangleList.size());
    }

    void drawFeatures(const Head& head) {
        upload(browMap, head.eyebrows);
        upload(eyeMap, head.eyes);
        upload(mouthMap, head.mouth);
        target(maskMap, 128);
        glEnablei(GL_BLEND, 0);
        glBlendFunci(0, GL_ONE_MINUS_DST_ALPHA, GL_DST_ALPHA);
        auto paint = [&] {
            for (const auto& patch : head.features) {
                const auto& q = patch.corners;
                const std::array quad{q[0], q[1], q[2], q[0], q[2], q[3]};
                switch (patch.feature) {
                    case Feature::brows:
                        draw(brows, browMap, quad);
                        break;
                    case Feature::eyes:
                        draw(eyes, eyeMap, quad);
                        break;
                    case Feature::mouth:
                        draw(mouth, mouthMap, quad);
                        break;
                }
            }
        };
        paint();
        // Recompute the coverage of overlapping features without disturbing pigment.
        glColorMaski(0, GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE);
        constexpr GLfloat empty[4]{};
        glClearNamedFramebufferfv(framebuffer, GL_COLOR, 0, empty);
        glBlendFunci(0, GL_ONE_MINUS_DST_ALPHA, GL_ONE);
        paint();
        glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    }

    void drawModel(const Head& head, const Body& body, const std::vector<Texture>& cloth, const PortraitLight& light,
                   int size) {
        upload(skinMap, head.faceDetail);
        glTextureParameteri(textures[skinMap], GL_TEXTURE_WRAP_S, GL_MIRRORED_REPEAT);
        upload(noseMap, head.noseDetail);
        upload(diffuseMap, light.diffuse);
        upload(specularMap, light.specular);
        glBindTextureUnit(1, textures[diffuseMap]);
        glBindTextureUnit(2, textures[specularMap]);
        for (std::size_t i = 0; i < cloth.size(); i++) upload(clothMap, cloth[i], cloth.size(), i);
        glTextureParameteri(textures[clothMap], GL_TEXTURE_WRAP_S, GL_MIRRORED_REPEAT);

        target(posedMap, size * 2, true);
        glDisablei(GL_BLEND, 0);
        glEnable(GL_DEPTH_TEST);
        draw(skin, skinMap, head.nose);
        draw(hair, skinMap, head.hair);
        draw(face, skinMap, head.face);
        // The default guests have no visible accessory or glasses.
        for (const auto& part : body) {
            if (part.surface == Surface::clothing) draw(clothing, clothMap, part.triangles);
            if (part.surface == Surface::shirt) {
                glTextureParameteri(textures[clothMap], GL_TEXTURE_WRAP_S, GL_REPEAT);
                glTextureParameteri(textures[clothMap], GL_TEXTURE_WRAP_T, GL_REPEAT);
                draw(shirt, clothMap, part.triangles);
            }
        }

        glDepthMask(GL_FALSE);
        glEnablei(GL_BLEND, 0);
        glBlendFunci(0, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        draw(features, maskMap, head.mask);
        draw(outline, noseMap, head.outline);
    }

    Texture finish(int size) {
        target(resultMap, size);
        glDisable(GL_DEPTH_TEST);
        glDisablei(GL_BLEND, 0);
        glViewportIndexedf(0, 0, 0, size, size);
        glBindTextureUnit(0, textures[posedMap]);
        glUniform1i(0, resolve);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        Texture result{size, size, Bytes(4 * size * size)};
        glGetTextureImage(textures[resultMap], 0, GL_RGBA, GL_UNSIGNED_BYTE, result.rgba.size(), result.rgba.data());
        return result;
    }
};
}  // namespace
}  // namespace portrait

Texture menuPortrait(const std::filesystem::path& files, unsigned size) { return menuGuestPortrait(files, 0, size); }

Texture menuGuestPortrait(const std::filesystem::path& files, unsigned guest, unsigned size) {
    const auto& profile = portrait::guestProfile(guest);
    if (size != 48 && size != 96) throw std::invalid_argument("Portrait size must be 48 or 96");
    const auto bodyFiles = loadArchive(files / "Scene/Model/MiiBody.szs");
    const auto head =
        portrait::makeHead(loadArchive(files / "contents/RFLRes01.arc"), portrait::headPose(bodyFiles), size, profile);
    const auto body = portrait::bodyGeometry(bodyFiles, size);
    const auto cloth = portrait::clothingTextures(bodyFiles);
    const auto light = portraitLight(bodyFiles);
    portrait::SavedState saved;
    portrait::Renderer renderer;
    renderer.setup(profile);
    renderer.drawFeatures(head);
    renderer.drawModel(head, body, cloth, light, size);
    return renderer.finish(size);
}
}  // namespace native
