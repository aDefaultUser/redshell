#include "strap.hpp"

#define GL_GLEXT_PROTOTYPES
#include <EGL/egl.h>
#include <GL/gl.h>
#include <GL/glext.h>

#include <array>
#include <stdexcept>
#include <string>

#include "archive.hpp"
#include "textures.hpp"

namespace native {
namespace {

// Each quad is split from its top left corner to its bottom right. Using the
// opposite diagonal changes interpolation at a few source texel boundaries.
constexpr auto vertexSource = R"(#version 450
out vec2 uv;
void main() {
    const int corners[6] = int[6](0, 1, 3, 0, 3, 2);
    int index = corners[gl_VertexID];
    uv = vec2(index & 1, index >> 1);
    gl_Position = vec4(uv * 2 - 1, 0, 1);
}
)";

// The artwork is filtered and quantized before blending the black fade.
// The display then combines three adjacent rows with weights 14, 36, 14.
// The order of the fused operations affects ties at the output precision.
constexpr auto fragmentSource = R"(#version 450
in vec2 uv;
out vec4 color;
uniform sampler2D image;
uniform int pass;
uniform int alpha;
void main() {
    if (pass == 0) {
        vec2 size = textureSize(image, 0);
        vec2 texel = uv * size;
        vec3 rgb = texture(image, texel / size).rgb;
        color = vec4(round(rgb * 255.0) / 255.0, 1);
    } else if (pass == 1) {
        color = vec4(0, 0, 0, float(alpha) / 255.0);
    } else {
        ivec2 p = ivec2(gl_FragCoord.xy);
        int last = textureSize(image, 0).y - 1;
        vec3 above = texelFetch(image, ivec2(p.x, max(0, p.y - 1)), 0).rgb;
        vec3 here  = texelFetch(image, p, 0).rgb;
        vec3 below = texelFetch(image, ivec2(p.x, min(last, p.y + 1)), 0).rgb;
        precise vec3 result = fma(below, vec3(14), fma(above, vec3(14), here * 36));
        color = vec4(result / 64.0, 1);
    }
}
)";

void attach(GLuint program, GLenum type, const char* text) {
    const auto shader = glCreateShader(type);
    glShaderSource(shader, 1, &text, nullptr);
    glCompileShader(shader);
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048]{};
        glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
        glDeleteShader(shader);
        throw std::runtime_error(std::string("Opening shader failed: ") + log);
    }
    glAttachShader(program, shader);
    glDeleteShader(shader);
}

void allocate(GLuint texture, int width, int height, const std::uint8_t* data) {
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
}

void checkGl() {
    if (auto error = glGetError(); error != GL_NO_ERROR)
        throw std::runtime_error("Opening render failed, GL error " + std::to_string(error));
}

}  // namespace

struct StrapRenderer::Impl {
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLContext context = EGL_NO_CONTEXT;
    std::array<GLuint, 2> artwork{};
    GLuint surface{}, output{};
    GLint pass{}, alpha{};

    void activate() const {
        if (!eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context))
            throw std::runtime_error("Could not activate an offscreen OpenGL context");
    }

    void init(const Textures& textures) {
        display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (display == EGL_NO_DISPLAY || !eglInitialize(display, nullptr, nullptr) || !eglBindAPI(EGL_OPENGL_API))
            throw std::runtime_error("Could not initialize EGL with OpenGL");
        context = eglCreateContext(display, nullptr, EGL_NO_CONTEXT, nullptr);
        if (context == EGL_NO_CONTEXT) throw std::runtime_error("Could not create an offscreen OpenGL context");
        activate();

        const GLuint program = glCreateProgram();
        attach(program, GL_VERTEX_SHADER, vertexSource);
        attach(program, GL_FRAGMENT_SHADER, fragmentSource);
        glLinkProgram(program);
        GLint linked = 0;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if (!linked) {
            char log[2048]{};
            glGetProgramInfoLog(program, sizeof(log), nullptr, log);
            throw std::runtime_error(std::string("Opening program failed: ") + log);
        }
        glUseProgram(program);
        pass = glGetUniformLocation(program, "pass");
        alpha = glGetUniformLocation(program, "alpha");
        GLuint vao{}, fbo{};
        glGenVertexArrays(1, &vao);
        glBindVertexArray(vao);
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glGenTextures(2, artwork.data());
        constexpr const char* names[] = {"strapA_16_9_832x456", "strapB_16_9_832x456"};
        for (unsigned i = 0; i < artwork.size(); ++i) {
            const auto it = textures.find(names[i]);
            if (it == textures.end() || it->second.width != 832 || it->second.height != height)
                throw std::runtime_error(std::string("Missing or invalid opening texture: ") + names[i]);
            allocate(artwork[i], it->second.width, it->second.height, it->second.rgba.data());
        }
        glGenTextures(1, &surface);
        glGenTextures(1, &output);
        allocate(surface, width, height, nullptr);
        allocate(output, width, height, nullptr);
        glViewport(0, 0, width, height);
        glDisable(GL_DITHER);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        checkGl();
    }

    void target(GLuint texture) {
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            throw std::runtime_error("Incomplete opening framebuffer");
    }

    void render(int index) {
        glUniform1i(pass, index);
        glDrawArrays(GL_TRIANGLES, 0, 6);
    }

    ~Impl() {
        // The context is private. Destroying it releases all of its graphics objects.
        if (context != EGL_NO_CONTEXT) {
            if (eglGetCurrentContext() == context)
                eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            eglDestroyContext(display, context);
        }
        if (display != EGL_NO_DISPLAY) eglTerminate(display);
    }
};

StrapRenderer::StrapRenderer(const std::filesystem::path& asset) : impl(std::make_unique<Impl>()) {
    impl->init(readTextures(decompress(readFile(asset))));
}
StrapRenderer::~StrapRenderer() = default;

std::vector<std::uint8_t> StrapRenderer::draw(unsigned textureIndex, std::uint8_t blackAlpha) {
    const auto texture = impl->artwork.at(textureIndex);
    impl->activate();
    impl->target(impl->surface);
    glBindTexture(GL_TEXTURE_2D, texture);
    impl->render(0);
    if (blackAlpha) {
        glEnable(GL_BLEND);
        glUniform1i(impl->alpha, blackAlpha);
        impl->render(1);
        glDisable(GL_BLEND);
    }
    impl->target(impl->output);
    glBindTexture(GL_TEXTURE_2D, impl->surface);
    impl->render(2);
    std::vector<std::uint8_t> rgba(width * height * 4);
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    checkGl();
    return rgba;
}

}  // namespace native
