#include "racer_renderer.hpp"

#include "course_assets.hpp"
#include "race_frame.hpp"
#include "racer_light.hpp"
#include "racer_look.hpp"
#include "racer_material.hpp"
#include "racer_shaders.hpp"
#include "rider_model.hpp"
#include "rider_motion.hpp"
#include "skeletal_animation.hpp"

#define GL_GLEXT_PROTOTYPES
#include <GL/glcorearb.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <iostream>
#include <map>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

namespace native::race {
namespace {

using Matrix = std::array<float, 12>;
using skeletal::concat;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string("Racer renderer: ") + message);
}

constexpr float lodDistance = 4000;  // Observed between 3920 and 4070 in both editions.
constexpr float shadowHeight = .8f;  // Vertical scale of the shadow volume.

GLint integer(GLenum name) {
    GLint value{};
    glGetIntegerv(name, &value);
    return value;
}

void toggle(GLenum state, bool enabled) {
    if (enabled) glEnable(state);
    else glDisable(state);
}

struct SavedState {
    static constexpr GLenum caps[] = {GL_DEPTH_TEST,   GL_CULL_FACE,           GL_DITHER,           GL_STENCIL_TEST,
                                      GL_COLOR_LOGIC_OP, GL_RASTERIZER_DISCARD, GL_POLYGON_OFFSET_FILL,
                                      GL_DEPTH_CLAMP,  GL_FRAMEBUFFER_SRGB,    GL_SAMPLE_ALPHA_TO_COVERAGE,
                                      GL_SAMPLE_ALPHA_TO_ONE, GL_SAMPLE_COVERAGE, GL_SAMPLE_MASK,
                                      GL_PRIMITIVE_RESTART, GL_CLIP_DISTANCE0};
    static constexpr GLenum blendKeys[] = {GL_BLEND_SRC_RGB,   GL_BLEND_DST_RGB,      GL_BLEND_SRC_ALPHA,
                                           GL_BLEND_DST_ALPHA, GL_BLEND_EQUATION_RGB, GL_BLEND_EQUATION_ALPHA};
    GLint program = integer(GL_CURRENT_PROGRAM), vertices = integer(GL_VERTEX_ARRAY_BINDING);
    GLint front = integer(GL_FRONT_FACE), cull = integer(GL_CULL_FACE_MODE);
    GLint depth = integer(GL_DEPTH_FUNC), write = integer(GL_DEPTH_WRITEMASK);
    GLint origin = integer(GL_CLIP_ORIGIN), mode = integer(GL_CLIP_DEPTH_MODE);
    GLint uniforms = integer(GL_UNIFORM_BUFFER_BINDING), storage = integer(GL_SHADER_STORAGE_BUFFER_BINDING);
    GLboolean blend = glIsEnabledi(GL_BLEND, 0), scissor = glIsEnabledi(GL_SCISSOR_TEST, 0);
    GLboolean enabled[std::size(caps)]{}, mask[4]{};
    GLint equation[std::size(blendKeys)]{}, textures[8]{}, samplers[8]{}, bounds[4]{}, polygon[2]{};
    struct Range {
        GLint buffer;
        GLint64 start, size;
    };
    Range ranges[3]{};  // Storage 0, uniforms 1 and 2.
    GLfloat viewport[4]{};
    GLdouble range[2]{};

    static Range indexed(GLenum binding, GLenum start, GLenum size, GLuint index) {
        Range r{};
        glGetIntegeri_v(binding, index, &r.buffer);
        glGetInteger64i_v(start, index, &r.start);
        glGetInteger64i_v(size, index, &r.size);
        return r;
    }

    SavedState() {
        glGetFloati_v(GL_VIEWPORT, 0, viewport);
        glGetIntegeri_v(GL_SCISSOR_BOX, 0, bounds);
        glGetIntegerv(GL_POLYGON_MODE, polygon);
        glGetDoublei_v(GL_DEPTH_RANGE, 0, range);
        glGetBooleani_v(GL_COLOR_WRITEMASK, 0, mask);
        ranges[0] = indexed(GL_SHADER_STORAGE_BUFFER_BINDING, GL_SHADER_STORAGE_BUFFER_START,
                            GL_SHADER_STORAGE_BUFFER_SIZE, 0);
        for (GLuint i = 1; i < 3; ++i)
            ranges[i] = indexed(GL_UNIFORM_BUFFER_BINDING, GL_UNIFORM_BUFFER_START, GL_UNIFORM_BUFFER_SIZE, i);
        for (unsigned i = 0; i < 8; ++i) {
            glGetIntegeri_v(GL_TEXTURE_BINDING_2D, i, &textures[i]);
            glGetIntegeri_v(GL_SAMPLER_BINDING, i, &samplers[i]);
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
        auto restore = [](GLenum target, GLuint index, const Range& r) {
            if (r.size > 0) glBindBufferRange(target, index, r.buffer, r.start, r.size);
            else glBindBufferBase(target, index, r.buffer);
        };
        restore(GL_SHADER_STORAGE_BUFFER, 0, ranges[0]);
        for (GLuint i = 1; i < 3; ++i) restore(GL_UNIFORM_BUFFER, i, ranges[i]);
        glBindBuffer(GL_UNIFORM_BUFFER, uniforms);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, storage);
        for (unsigned i = 0; i < 8; ++i) {
            glBindTextureUnit(i, textures[i]);
            glBindSampler(i, samplers[i]);
        }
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
        if (blend) glEnablei(GL_BLEND, 0);
        else glDisablei(GL_BLEND, 0);
        if (scissor) glEnablei(GL_SCISSOR_TEST, 0);
        else glDisablei(GL_SCISSOR_TEST, 0);
        for (unsigned i = 0; i < std::size(caps); ++i) toggle(caps[i], enabled[i]);
    }
};

struct PixelUpload {
    GLint buffer = integer(GL_PIXEL_UNPACK_BUFFER_BINDING);
    static constexpr GLenum keys[] = {GL_UNPACK_ALIGNMENT, GL_UNPACK_ROW_LENGTH, GL_UNPACK_SKIP_ROWS,
                                      GL_UNPACK_SKIP_PIXELS, GL_UNPACK_IMAGE_HEIGHT, GL_UNPACK_SKIP_IMAGES};
    GLint values[std::size(keys)]{};
    PixelUpload() {
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        for (unsigned k = 0; k < std::size(keys); ++k) {
            values[k] = integer(keys[k]);
            glPixelStorei(keys[k], k ? 0 : 1);
        }
    }
    ~PixelUpload() {
        for (unsigned k = 0; k < std::size(keys); ++k) glPixelStorei(keys[k], values[k]);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, buffer);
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
        throw std::runtime_error(std::string("Racer shader failed: ") + log);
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
        GLint linked{};
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if (!linked) {
            char log[4096]{};
            glGetProgramInfoLog(program, sizeof(log), nullptr, log);
            throw std::runtime_error(std::string("Racer program failed: ") + log);
        }
        return program;
    } catch (...) {
        glDeleteProgram(program);
        throw;
    }
}

GLuint upload(const std::vector<Texture>& levels) {
    require(!levels.empty(), "empty texture");
    GLuint id{};
    glCreateTextures(GL_TEXTURE_2D, 1, &id);
    glTextureStorage2D(id, GLsizei(levels.size()), GL_RGBA8, levels.front().width, levels.front().height);
    for (unsigned level = 0; level < levels.size(); ++level)
        glTextureSubImage2D(id, GLint(level), 0, 0, levels[level].width, levels[level].height, GL_RGBA,
                            GL_UNSIGNED_BYTE, levels[level].rgba.data());
    return id;
}

struct FrameBlock {
    float projection[4], sun[4], sunlight[4], ambient[4];
};

struct Joint {
    float position[12];
    float normal[12];  // Three rows padded to four columns.
};

// Raster state of one material. Opaque parts store a zero destination alpha,
// which keeps the kart shadows off the karts. Translucent parts keep it.
struct Raster {
    bool skip{}, cull{}, blend{}, depthTest{}, depthWrite{}, alpha{}, subtract{};
    GLenum cullFace{GL_BACK}, depthFunc{GL_LEQUAL}, source{GL_ONE}, destination{GL_ZERO};

    Raster(const back::Material& m, const driver::MaterialProgram& p, bool translucent) {
        skip = m.cull == 3;
        cull = m.cull == 1 || m.cull == 2;
        cullFace = m.cull == 1 ? GL_FRONT : GL_BACK;
        depthTest = p.depthMode & 1;
        depthFunc = GL_NEVER + ((p.depthMode >> 1) & 7);
        depthWrite = depthTest && (p.depthMode & 16);
        alpha = !translucent;
        blend = p.blendMode & 1;
        subtract = blend && (p.blendMode & 0x800);
        constexpr GLenum sources[] = {GL_ZERO,       GL_ONE,           GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR,
                                      GL_SRC1_ALPHA, GL_ONE_MINUS_SRC1_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA};
        constexpr GLenum destinations[] = {GL_ZERO,       GL_ONE,           GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR,
                                           GL_SRC1_ALPHA, GL_ONE_MINUS_SRC1_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA};
        source = subtract ? GL_ONE : sources[(p.blendMode >> 8) & 7];
        destination = subtract ? GL_ONE : destinations[(p.blendMode >> 5) & 7];
    }

    void apply() const {
        toggle(GL_CULL_FACE, cull);
        glCullFace(cullFace);
        toggle(GL_DEPTH_TEST, depthTest);
        glDepthFunc(depthFunc);
        glDepthMask(depthWrite);
        glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, alpha);
        if (blend) {
            glEnablei(GL_BLEND, 0);
            glBlendEquationi(0, subtract ? GL_FUNC_REVERSE_SUBTRACT : GL_FUNC_ADD);
            // The stored alpha is the constant from the shader, not a blend.
            glBlendFuncSeparatei(0, source, destination, GL_ONE, GL_ZERO);
        } else {
            glDisablei(GL_BLEND, 0);
        }
    }
};

struct SamplerKey {
    unsigned wrapS, wrapT, minFilter, magFilter;
    float bias;
    auto operator<=>(const SamplerKey&) const = default;
};

struct GpuMesh {
    struct Batch {
        GLint first;
        GLsizei count;
        unsigned material;
        bool translucent;
    };
    struct Surface {
        GLintptr block;
        Raster raster;
        std::array<GLuint, 8> samplers{};
        std::array<std::string, 8> textures;
        bool eyes{};
    };
    GLuint vao{}, buffer{};
    std::vector<Batch> batches;
    std::vector<Surface> surfaces;
    unsigned slots{};
    const back::Model* model{};

    GpuMesh() = default;
    GpuMesh(const GpuMesh&) = delete;
    GpuMesh& operator=(const GpuMesh&) = delete;
    ~GpuMesh() {
        glDeleteVertexArrays(1, &vao);
        glDeleteBuffers(1, &buffer);
    }
};

// One racer's pose for one simulation tick, in that tick's view space.
struct Pose {
    std::vector<std::pair<const GpuMesh*, std::vector<back::Transform>>> parts;
    const GpuMesh* driver{};  // Full detail, drawn near the camera.
    std::vector<back::Transform> driverPose;
    std::vector<back::Transform> lodPose;
    std::vector<back::Transform> shadowPose;
    std::string eyes;
    bool hidden{};  // a bullet takes the kart's place
};

struct Snapshot {
    unsigned tick{};
    bool valid{};
    std::array<Pose, 12> racers;
};

Matrix product(const Matrix& view, const course::Transform3& world) { return concat(view, Matrix(world)); }

back::Transform transform(const Matrix& eye, bool uniform) { return {eye, skeletal::normalTransform(eye, uniform)}; }

void blend(std::vector<back::Transform>& a, const std::vector<back::Transform>& b, float t) {
    for (unsigned i = 0; i < a.size() && i < b.size(); ++i) {
        for (unsigned k = 0; k < 12; ++k) a[i].position[k] = std::lerp(a[i].position[k], b[i].position[k], t);
        for (unsigned k = 0; k < 9; ++k) a[i].normal[k] = std::lerp(a[i].normal[k], b[i].normal[k], t);
    }
}

}  // namespace

struct RacerRenderer::Impl {
    struct Racer {
        rider::Racer data;
        rider::Motion motion;
        std::map<std::string, std::unique_ptr<GpuMesh>> meshes;
        // Keyed by archive, "d:" for the driver and "v:" for the vehicle, then texture name.
        std::map<std::string, GLuint> textures;
        std::map<std::string, const std::vector<Texture>*> sources;
        Matrix seat{};
        Racer(rider::Racer racer, const Archive& common) : data(std::move(racer)), motion(data, common) {}
    };

    const bool retro;
    RacerLighting lighting;
    std::vector<std::unique_ptr<Racer>> racers;
    std::map<SamplerKey, GLuint> samplers;
    std::array<GLuint, 2> lightMaps{};
    std::vector<RacerMaterial> blocks;
    GLintptr blockStride{};
    GLintptr shadowBlock{};
    GLuint program{}, shader{}, empty{}, materials{}, frameBuffer{}, joints{};
    std::size_t jointCapacity{};
    std::array<Snapshot, 4> history{};
    std::vector<Joint> scratch;

    Impl(const std::filesystem::path& files, const std::filesystem::path& mod, const course::CourseAssets& assets,
         const rider::Grid& grid, unsigned count)
        : retro(!mod.empty()), lighting(assets.members, assets.common) {
        for (const auto& note : lighting.diagnostics()) std::clog << "Racer lighting: " << note << "\n";
        const skeletal::Reader seats{assets.common.at("kartDriverDispParam.bin")};
        require(seats.word(0) == 36 && seats.word(4) == 48, "bad seat table");
        for (const auto& entry : std::span(grid).first(count)) {
            auto& racer = *racers.emplace_back(std::make_unique<Racer>(
                rider::loadRacer(files, entry.driverId, entry.vehicleId, mod, entry.variant), assets.common));
            const auto offset = 8 + 56 * (48 * entry.vehicleId + entry.driverId);
            racer.seat = {1, 0, 0, 0, 0, 1, 0, seats.real(offset), 0, 0, 1, seats.real(offset + 4)};
        }
        try {
            init();
        } catch (...) {
            release();
            throw;
        }
    }

    ~Impl() { release(); }

    void release() {
        for (auto& racer : racers) {
            racer->meshes.clear();
            for (auto& [name, id] : racer->textures) glDeleteTextures(1, &id);
            racer->textures.clear();
        }
        for (auto& [key, id] : samplers) glDeleteSamplers(1, &id);
        samplers.clear();
        glDeleteTextures(2, lightMaps.data());
        const GLuint buffers[] = {materials, frameBuffer, joints};
        glDeleteBuffers(3, buffers);
        glDeleteVertexArrays(1, &empty);
        glDeleteProgram(program);
        glDeleteProgram(shader);
        materials = frameBuffer = joints = empty = program = shader = 0;
    }

    GLuint sampler(const back::Sampler& s) {
        require(s.wrapS <= 2 && s.wrapT <= 2 && s.minFilter < 6 && s.magFilter < 2, "invalid sampler");
        const SamplerKey key{s.wrapS, s.wrapT, s.minFilter, s.magFilter,
                             std::trunc(std::clamp(s.bias, -4.f, 3.99f) * 32.f) / 32.f};
        auto [it, inserted] = samplers.try_emplace(key);
        if (!inserted) return it->second;
        constexpr GLenum wrap[] = {GL_CLAMP_TO_EDGE, GL_REPEAT, GL_MIRRORED_REPEAT};
        constexpr GLenum filter[] = {GL_NEAREST,
                                     GL_LINEAR,
                                     GL_NEAREST_MIPMAP_NEAREST,
                                     GL_LINEAR_MIPMAP_NEAREST,
                                     GL_NEAREST_MIPMAP_LINEAR,
                                     GL_LINEAR_MIPMAP_LINEAR};
        auto& id = it->second;
        glCreateSamplers(1, &id);
        glSamplerParameteri(id, GL_TEXTURE_WRAP_S, wrap[s.wrapS]);
        glSamplerParameteri(id, GL_TEXTURE_WRAP_T, wrap[s.wrapT]);
        glSamplerParameteri(id, GL_TEXTURE_MIN_FILTER, filter[s.minFilter]);
        glSamplerParameteri(id, GL_TEXTURE_MAG_FILTER, filter[s.magFilter]);
        glSamplerParameterf(id, GL_TEXTURE_LOD_BIAS, key.bias);
        return id;
    }

    GLuint texture(Racer& racer, const std::string& name) {
        if (const auto found = racer.textures.find(name); found != racer.textures.end()) return found->second;
        const auto source = racer.sources.find(name);
        require(source != racer.sources.end(), "missing racer texture");
        const PixelUpload unpack;
        return racer.textures[name] = upload(*source->second);
    }

    void prepare(Racer& racer, const std::string& name, rider::Mesh& mesh, const Bytes& brres, const char* prefix) {
        auto gpu = std::make_unique<GpuMesh>();
        auto& model = mesh.model;
        gpu->model = &model;
        gpu->slots = unsigned(model.envelopes.size());
        for (const auto& [key, levels] : model.textures) racer.sources.try_emplace(prefix + key, &levels);
        const auto reflect = viewReflections(brres, name);
        struct Point {
            std::array<float, 3> position, normal;
            std::array<float, 2> uv;
            std::array<std::uint8_t, 4> color;
            std::uint32_t slot;
        };
        std::vector<Point> points;
        std::map<std::pair<unsigned, unsigned>, unsigned> surfaces;
        for (auto& draw : model.draws) {
            const auto& material = model.materials.at(draw.material);
            // Shapes sharing a material can differ in their reflection space.
            const bool view = draw.shape < reflect.size() && reflect[draw.shape];
            const unsigned variant = unsigned(view) | unsigned(draw.translucent) << 1;
            auto [it, inserted] = surfaces.try_emplace({draw.material, variant}, unsigned(gpu->surfaces.size()));
            if (inserted) {
                const auto& program = mesh.programs.at(draw.material);
                GpuMesh::Surface surface{GLintptr(blocks.size()) * blockStride,
                                         Raster(material, program, draw.translucent), {}, {}, false};
                blocks.push_back(racerMaterial(material, program, view, draw.translucent));
                surface.eyes = material.name.find("eye") != std::string::npos;
                for (const auto& s : material.samplers) {
                    surface.samplers[s.unit] = sampler(s);
                    surface.textures[s.unit] = s.name == "lm_0" || s.name == "lm_1" ? s.name : prefix + s.name;
                }
                gpu->surfaces.push_back(std::move(surface));
            }
            gpu->batches.push_back({GLint(points.size()), GLsizei(draw.triangles.size()), it->second, draw.translucent});
            for (const auto& v : draw.triangles) points.push_back({v.position, v.normal, v.uv, v.color, v.matrix});
            // The motion keeps its own skeleton copies. Free the expanded geometry.
            draw.triangles = {};
        }
        glCreateVertexArrays(1, &gpu->vao);
        glCreateBuffers(1, &gpu->buffer);
        glNamedBufferStorage(gpu->buffer, GLsizeiptr(points.size() * sizeof(Point)), points.data(), 0);
        glVertexArrayVertexBuffer(gpu->vao, 0, gpu->buffer, 0, sizeof(Point));
        auto attribute = [&](GLuint index, GLint count, GLenum type, GLuint offset, bool normalized = false) {
            glEnableVertexArrayAttrib(gpu->vao, index);
            glVertexArrayAttribBinding(gpu->vao, index, 0);
            glVertexArrayAttribFormat(gpu->vao, index, count, type, normalized, offset);
        };
        attribute(0, 3, GL_FLOAT, offsetof(Point, position));
        attribute(1, 3, GL_FLOAT, offsetof(Point, normal));
        attribute(2, 2, GL_FLOAT, offsetof(Point, uv));
        attribute(3, 4, GL_UNSIGNED_BYTE, offsetof(Point, color), true);
        glEnableVertexArrayAttrib(gpu->vao, 4);
        glVertexArrayAttribBinding(gpu->vao, 4, 0);
        glVertexArrayAttribIFormat(gpu->vao, 4, 1, GL_UNSIGNED_INT, offsetof(Point, slot));
        jointCapacity += gpu->slots;
        racer.meshes.emplace(name, std::move(gpu));
    }

    void init() {
        program = link(racer_shaders::vertex, racer_shaders::fragment);
        shader = link(racer_shaders::screen, racer_shaders::shade);
        glCreateVertexArrays(1, &empty);
        GLint alignment = 256;
        glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &alignment);
        blockStride = (GLintptr(sizeof(RacerMaterial)) + alignment - 1) / alignment * alignment;

        shadowBlock = 0;
        blocks.push_back(shadowMaterial(retro));
        {
            const PixelUpload unpack;
            for (auto& racer : racers) {
                auto& data = racer->data;
                for (auto& [name, mesh] : data.driver.meshes)
                    if (name == "model" || name == "model_lod") prepare(*racer, name, mesh, data.driver.brres, "d:");
                for (auto& [name, mesh] : data.vehicle.meshes) prepare(*racer, name, mesh, data.vehicle.brres, "v:");
                require(racer->meshes.contains("model") && racer->meshes.contains("shadow"), "incomplete racer");
                // Upload every bound texture now. Only alternate eye patterns load on first use.
                for (const auto& [name, mesh] : racer->meshes)
                    for (const auto& surface : mesh->surfaces)
                        for (const auto& key : surface.textures)
                            if (!key.empty() && key != "lm_0" && key != "lm_1") texture(*racer, key);
            }
            // Generated light maps replace the archive placeholders named lm_0 and lm_1.
            glCreateTextures(GL_TEXTURE_2D, 2, lightMaps.data());
            for (auto id : lightMaps) glTextureStorage2D(id, 1, GL_RGBA8, 32, 32);
        }
        std::vector<std::uint8_t> bytes(blocks.size() * blockStride);
        for (unsigned i = 0; i < blocks.size(); ++i) std::memcpy(bytes.data() + i * blockStride, &blocks[i], sizeof(RacerMaterial));
        glCreateBuffers(1, &materials);
        glNamedBufferStorage(materials, GLsizeiptr(bytes.size()), bytes.data(), 0);
        blocks = {};
        glCreateBuffers(1, &frameBuffer);
        glNamedBufferStorage(frameBuffer, sizeof(FrameBlock), nullptr, GL_DYNAMIC_STORAGE_BIT);
        // Every mesh once per racer, growing if a racer repeats a mesh.
        glCreateBuffers(1, &joints);
        glNamedBufferStorage(joints, GLsizeiptr(jointCapacity * sizeof(Joint)), nullptr, GL_DYNAMIC_STORAGE_BIT);
        scratch.reserve(jointCapacity);
    }

    void update(const RaceFrame& frame) {
        auto& snapshot = history[frame.status.tick % history.size()];
        snapshot.tick = frame.status.tick;
        snapshot.valid = true;
        const Matrix& view = frame.view.view;
        for (unsigned i = 0; i < racers.size(); ++i) {
            auto& racer = *racers[i];
            const auto& state = frame.racers[i];
            std::array<course::WheelState, 4> wheels{};
            for (unsigned w = 0; w < wheels.size(); ++w) {
                wheels[w].center = state.wheels[w];
                wheels[w].tireRadius = state.tireRadii[w];
                wheels[w].initial = false;
            }
            const course::DriverInput input{state.accelerate, state.steering, state.racing,
                                            state.wheel,      state.brake,    state.drift};
            // Kart animation clocks restart with the grid, as in the validated motion.
            if (frame.status.phase == Phase::grid && frame.status.gridTick == 0) racer.motion.reset();
            const auto& look = frame.items.status[i];
            holdHubs(wheels, state.pose, look.pressY);
            auto scene = racer.motion.advance(state.state, input, frame.view, &state.pose, &wheels);
            auto& pose = snapshot.racers[i];
            pose.hidden = look.bullet;
            pose.parts.clear();
            pose.driver = nullptr;
            pose.eyes = scene.eyeTexture.empty() ? std::string() : "d:" + scene.eyeTexture;
            std::optional<Matrix> body;
            for (auto& part : scene.parts) {
                const auto found = racer.meshes.find(part.mesh);
                if (found == racer.meshes.end()) continue;
                const auto* mesh = found->second.get();
                if (part.mesh == "body") {
                    const auto& root = mesh->model->bones.front();
                    body = concat(part.pose.matrices.at(root.matrix).position, root.inverse);
                }
                if (part.driver) {
                    pose.driver = mesh;
                    pose.driverPose = std::move(part.pose.matrices);
                } else {
                    pose.parts.emplace_back(mesh, std::move(part.pose.matrices));
                }
            }
            require(body && pose.driver, "missing body or driver pose");
            auto rigid = [](const GpuMesh& mesh, const Matrix& place, bool uniform) {
                std::vector<back::Transform> result(mesh.slots);
                for (const auto& bone : mesh.model->bones)
                    result.at(bone.matrix) = transform(concat(place, bone.bind), uniform);
                return result;
            };
            if (const auto lod = racer.meshes.find("model_lod"); lod != racer.meshes.end())
                pose.lodPose = rigid(*lod->second, concat(*body, racer.seat), true);
            const Matrix squash{1, 0, 0, 0, 0, shadowHeight, 0, 0, 0, 0, 1, 0};
            pose.shadowPose = rigid(*racer.meshes.at("shadow"), concat(product(view, state.pose), squash), false);
            if (const auto shape = itemLook(view, state.pose, look)) {
                for (auto& part : pose.parts) reshape(part.second, *shape);
                for (auto* matrices : {&pose.driverPose, &pose.lodPose, &pose.shadowPose}) reshape(*matrices, *shape);
            }
        }
    }

    const Snapshot* find(unsigned tick) const {
        const auto& s = history[tick % history.size()];
        return s.valid && s.tick == tick ? &s : nullptr;
    }

    // Queue one mesh pose. Returns the first joint of the copy.
    int queue(const std::vector<back::Transform>& a, const std::vector<back::Transform>* b, float t) {
        const int first = int(scratch.size());
        std::vector<back::Transform> mixed;
        const auto* source = &a;
        if (b && t > 0) {
            mixed = a;
            blend(mixed, *b, t);
            source = &mixed;
        }
        for (const auto& m : *source) {
            Joint j{};
            std::copy(m.position.begin(), m.position.end(), j.position);
            for (unsigned row = 0; row < 3; ++row)
                for (unsigned k = 0; k < 3; ++k) j.normal[4 * row + k] = m.normal[3 * row + k];
            scratch.push_back(j);
        }
        return first;
    }

    struct Item {
        Racer* racer;
        const GpuMesh* mesh;
        int base;
        const std::string* eyes;
    };

    void submit(const Item& item, bool translucent) {
        glBindVertexArray(item.mesh->vao);
        glUniform1i(0, item.base);
        auto& racer = *item.racer;
        for (const auto& batch : item.mesh->batches) {
            if (batch.translucent != translucent) continue;
            const auto& surface = item.mesh->surfaces[batch.material];
            if (surface.raster.skip) continue;
            surface.raster.apply();
            glBindBufferRange(GL_UNIFORM_BUFFER, 2, materials, surface.block, sizeof(RacerMaterial));
            for (unsigned unit = 0; unit < 8; ++unit) {
                const auto& name = surface.textures[unit];
                if (name.empty()) continue;
                GLuint id;
                if (name == "lm_0" || name == "lm_1") id = lightMaps[name.back() - '0'];
                else if (surface.eyes && unit == 0 && !item.eyes->empty() && racer.sources.contains(*item.eyes))
                    id = texture(racer, *item.eyes);
                else id = texture(racer, name);
                glBindTextureUnit(unit, id);
                glBindSampler(unit, surface.samplers[unit]);
            }
            glDrawArrays(GL_TRIANGLES, batch.first, batch.count);
        }
    }

    void draw(const RaceFrame& frame) {
        const auto* a = find(frame.status.tick);
        if (!a) return;
        const auto* b = frame.fraction > 0 ? find(frame.status.tick + 1) : nullptr;
        const float t = b ? frame.fraction : 0.f;
        const auto& view = frame.view;
        require(view.fovY > 0 && view.fovY < 180 && std::isfinite(view.aspect), "invalid camera lens");

        lighting.update(view.view);
        if (lighting.changed()) {
            const PixelUpload unpack;
            for (unsigned m = 0; m < 2; ++m)
                glTextureSubImage2D(lightMaps[m], 0, 0, 0, 32, 32, GL_RGBA, GL_UNSIGNED_BYTE,
                                    lighting.maps()[m].rgba.data());
        }
        FrameBlock block{{view.projection[0], view.projection[5], view.projection[10], view.projection[11]}, {}, {}, {}};
        const auto& sun = lighting.sun();
        const auto ambient = lighting.ambient();
        for (unsigned k = 0; k < 4; ++k) {
            block.sun[k] = k < 3 ? sun.position[k] : 1.f;
            block.sunlight[k] = sun.color[k] / 255.f;
            block.ambient[k] = ambient[k] / 255.f;
        }

        // Queue every visible pose, then upload all joints at once.
        scratch.clear();
        std::vector<Item> items, shadows;
        // View depth and item range of each racer, for the translucent parts.
        std::vector<std::tuple<float, std::size_t, std::size_t>> order;
        for (unsigned i = 0; i < racers.size(); ++i) {
            const auto& pa = a->racers[i];
            const auto* pb = b ? &b->racers[i] : nullptr;
            if (pa.hidden) continue;
            auto& racer = *racers[i];
            const auto& chassis = frame.racers[i].pose;
            const std::array<float, 3> offset{chassis[3] - view.eye[0], chassis[7] - view.eye[1], chassis[11] - view.eye[2]};
            const float distance2 = offset[0] * offset[0] + offset[1] * offset[1] + offset[2] * offset[2];
            const float depth = view.view[8] * chassis[3] + view.view[9] * chassis[7] + view.view[10] * chassis[11] + view.view[11];
            const auto start = items.size();
            shadows.push_back({&racer, racer.meshes.at("shadow").get(),
                               queue(pa.shadowPose, pb ? &pb->shadowPose : nullptr, t), &pa.eyes});
            const auto lod = racer.meshes.find("model_lod");
            if (distance2 > lodDistance * lodDistance && lod != racer.meshes.end())
                items.push_back({&racer, lod->second.get(), queue(pa.lodPose, pb ? &pb->lodPose : nullptr, t), &pa.eyes});
            else
                items.push_back({&racer, pa.driver, queue(pa.driverPose, pb ? &pb->driverPose : nullptr, t), &pa.eyes});
            for (unsigned p = 0; p < pa.parts.size(); ++p) {
                const auto* other = pb && p < pb->parts.size() && pb->parts[p].first == pa.parts[p].first
                                        ? &pb->parts[p].second
                                        : nullptr;
                items.push_back({&racer, pa.parts[p].first, queue(pa.parts[p].second, other, t), &pa.eyes});
            }
            order.emplace_back(depth, start, items.size());
        }
        const SavedState saved;
        if (scratch.size() > jointCapacity) {
            // Karts without rear wheel meshes draw their front wheels twice.
            jointCapacity = scratch.size() * 2;
            glDeleteBuffers(1, &joints);
            glCreateBuffers(1, &joints);
            glNamedBufferStorage(joints, GLsizeiptr(jointCapacity * sizeof(Joint)), nullptr, GL_DYNAMIC_STORAGE_BIT);
        }
        glNamedBufferSubData(joints, 0, GLsizeiptr(scratch.size() * sizeof(Joint)), scratch.data());
        glNamedBufferSubData(frameBuffer, 0, sizeof block, &block);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, joints);
        glBindBufferBase(GL_UNIFORM_BUFFER, 1, frameBuffer);
        glUseProgram(program);

        // Opaque scenery leaves destination alpha at zero on the original.
        constexpr GLfloat clear[4]{};
        glColorMaski(0, GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE);
        glClearBufferfv(GL_COLOR, 0, clear);

        // Count shadow volume faces behind the scenery into destination alpha.
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_GEQUAL);
        glDepthMask(GL_FALSE);
        glEnable(GL_CULL_FACE);
        glEnablei(GL_BLEND, 0);
        glBlendFuncSeparatei(0, GL_ONE, GL_ONE, GL_ONE, GL_ONE);
        glBindBufferRange(GL_UNIFORM_BUFFER, 2, materials, shadowBlock, sizeof(RacerMaterial));
        for (const auto& item : shadows) {
            glBindVertexArray(item.mesh->vao);
            glUniform1i(0, item.base);
            for (const auto& batch : item.mesh->batches) {
                glCullFace(GL_FRONT);
                glBlendEquationi(0, GL_FUNC_ADD);
                glDrawArrays(GL_TRIANGLES, batch.first, batch.count);
                glCullFace(GL_BACK);
                glBlendEquationi(0, GL_FUNC_REVERSE_SUBTRACT);
                glDrawArrays(GL_TRIANGLES, batch.first, batch.count);
            }
        }

        for (const auto& item : items) submit(item, false);
        // Translucent parts follow, farthest racer first.
        std::stable_sort(order.begin(), order.end(), [](const auto& x, const auto& y) { return std::get<0>(x) < std::get<0>(y); });
        for (const auto& [depth, first, last] : order)
            for (auto i = first; i < last; ++i) submit(items[i], true);

        // Darken by the remaining shadow alpha and restore an opaque target.
        glUseProgram(shader);
        glBindVertexArray(empty);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glEnablei(GL_BLEND, 0);
        glBlendEquationi(0, GL_FUNC_ADD);
        glBlendFuncSeparatei(0, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA, GL_ONE, GL_ZERO);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
};

RacerRenderer::RacerRenderer(const std::filesystem::path& files, const std::filesystem::path& mod,
                             const course::CourseAssets& assets, const Selection& selection, const rider::Grid& grid) {
    require(grid.front().driverId == selection.driver && grid.front().vehicleId == selection.vehicle,
            "the grid does not start with the selected player");
    impl = std::make_unique<Impl>(files, mod, assets, grid, racerCount(selection));
}
RacerRenderer::~RacerRenderer() = default;
void RacerRenderer::update(const RaceFrame& frame) { impl->update(frame); }
void RacerRenderer::draw(const RaceFrame& frame) { impl->draw(frame); }

}  // namespace native::race
