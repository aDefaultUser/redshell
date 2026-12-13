#include "title_renderer.hpp"

#define GL_GLEXT_PROTOTYPES
#include <EGL/egl.h>
#include <GL/gl.h>
#include <GL/glext.h>

#include <array>
#include <stdexcept>
#include <string>

#include "archive.hpp"
#include "menu_resources.hpp"
#include "prompt/animation/prompt_animation.hpp"
#include "textures.hpp"

namespace native {
namespace {

// Each quad is split from its top left corner to its bottom right. Using the
// opposite diagonal changes interpolation at a few source texel boundaries.
constexpr auto vertexSource = R"(#version 450
out vec2 uv;
uniform int pass;
uniform vec4 rect;
uniform vec2 range;
void main() {
    const int corners[6] = int[6](0, 1, 3, 0, 3, 2);
    int index = corners[gl_VertexID];
    uv = vec2(index & 1, index >> 1);
    gl_Position = vec4(mix(rect.xy, rect.zw, uv), 0, 1);
    uv.y = mix(range.x, range.y, uv.y);
    if (pass == 5 || pass == 6) uv.x *= 0.1;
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
    } else if (pass >= 3) {
        vec2 size = textureSize(image, 0);
        vec2 texel = uv * size;
        ivec4 value = ivec4(round(texture(image, texel / size)*255.0));
        // The upper check pattern uses a tinted black point.
        if (pass == 4) {
            ivec3 low = ivec3(195,188,188);
            value.rgb = (low * 256 + (255-low) * (value.rgb + (value.rgb >> 7)) + 128) >> 8;
        }
        if (pass == 5 || pass == 6) {
            ivec4 low = pass == 5 ? ivec4(255,255,255,0) : ivec4(0);
            ivec4 high = pass == 5 ? ivec4(246,246,246,255) : ivec4(209,209,209,40);
            value = (low * 256 + (high-low) * (value + (value >> 7)) + 128) >> 8;
        }
        value.a = (value.a * (alpha + (alpha >> 7)) + 128) >> 8;
        if(pass==7 && value.a==0) discard;
        color = vec4(value)/255.0;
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
        throw std::runtime_error(std::string("Title shader failed: ") + log);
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
        throw std::runtime_error("Title render failed, GL error " + std::to_string(error));
}

}  // namespace

struct TitleRenderer::Impl {
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLContext context = EGL_NO_CONTEXT;
    enum Layer {
        logo,
        background,
        blurredLogo,
        blurredBackground,
        pattern,
        bottomLeft,
        bottomRight,
        bottomCurve,
        check,
        topLeft,
        topRight,
        topCurve,
        layerCount
    };
    using Layers = std::array<GLuint, layerCount>;
    Layers artwork{}, other{}, single{};
    GLuint surface{}, output{}, depth{};
    GLint pass{}, alpha{}, rect{}, range{};

    void activate() const {
        if (!eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context))
            throw std::runtime_error("Could not activate an offscreen OpenGL context");
    }

    void init(const Title& title) {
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
            throw std::runtime_error(std::string("Title program failed: ") + log);
        }
        glUseProgram(program);
        pass = glGetUniformLocation(program, "pass");
        alpha = glGetUniformLocation(program, "alpha");
        rect = glGetUniformLocation(program, "rect");
        range = glGetUniformLocation(program, "range");
        GLuint vao{}, fbo{};
        glGenVertexArrays(1, &vao);
        glBindVertexArray(vao);
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glGenTextures(artwork.size(), artwork.data());
        unsigned i = 0;
        for (const Texture* t : {&title.logo, &title.background, &title.blurredLogo, &title.blurredBackground,
                                 &title.pattern, &title.bottomLeft, &title.bottomRight, &title.bottomCurve,
                                 &title.check, &title.topLeft, &title.topRight, &title.topCurve})
            allocate(artwork[i++], t->width, t->height, t->rgba.data());
        glBindTexture(GL_TEXTURE_2D, artwork[pattern]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glCreateRenderbuffers(1, &depth);
        glNamedRenderbufferStorage(depth,GL_DEPTH_COMPONENT24,width,height);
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
            throw std::runtime_error("Incomplete title framebuffer");
    }

    void render(int index) {
        glUniform1i(pass, index);
        glDrawArrays(GL_TRIANGLES, 0, 6);
    }

    void load(Layers& layers, const MenuResources& files) {
        static constexpr std::array names{
            "tt_pattern_chek_bokashi_32x32.tpl", "tt_obi_bottom_left_000.tpl", "tt_obi_bottom_right_000.tpl",
            "tt_obi_bottom_curve_000.tpl",       "tt_obi_check_000.tpl",       "tt_obi_top_left_000.tpl",
            "tt_obi_top_right_000.tpl",          "tt_obi_top_curve_000.tpl"};
        static_assert(names.size() == layerCount - pattern);
        if (!layers[pattern]) glGenTextures(names.size(), layers.data() + pattern);
        for (unsigned i = 0; i < names.size(); ++i) {
            const auto t = decodeTpl(files.at(std::string("bg/timg/") + names[i]));
            allocate(layers[pattern + i], t.width, t.height, t.rgba.data());
        }
        glBindTexture(GL_TEXTURE_2D, layers[pattern]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        checkGl();
    }

    void overlay(GLuint texture, float x0, float y0, float x1, float y1, int opacity = 255, float t0 = 0, float t1 = 1,
                 int mode = 3) {
        glBindTexture(GL_TEXTURE_2D, texture);
        glUniform4f(rect, x0 / 320 - 1, y0 / 264 - 1, x1 / 320 - 1, y1 / 264 - 1);
        glUniform2f(range, t0, t1);
        glUniform1i(alpha, opacity);
        render(mode);
    }

    void ribbons(const Layers& layers, bool options) {
        // The two ribbons straddle the caption plane. Transparent edges
        // leave the background depth visible to the controls drawn later.
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
        glClear(GL_DEPTH_BUFFER_BIT);
        glDepthFunc(GL_LEQUAL);
        glEnable(GL_DEPTH_TEST);
        glDepthRange(.5-.05/128, .5-.05/128);
        overlay(layers[bottomLeft], -21, 371.45, 119, 464.55, 255, 1, 0, 7);
        overlay(layers[bottomRight], 280, 371.45, 632.8, 464.55, 255, 1, 0, 7);
        overlay(layers[bottomCurve], 119, 371.45, 280.7, 464.55, 255, 1, 0, 7);
        overlay(layers[check], 527.384644, 419, 637, 469, 255, 1, 0);
        glDepthRange(.5+.05/128, .5+.05/128);
        if (options) {
            overlay(layers[topLeft], 75.86386f, -7.55f, 266.26387f, 85.55f, 255, 0, 1, 7);
            overlay(layers[topCurve], 266.34720f, -7.55f, 428.04722f, 85.55f, 255, 0, 1, 7);
            overlay(layers[topRight], 428.19729f, -7.55f, 761.79733f, 85.55f, 255, 0, 1, 7);
            overlay(layers[topLeft], -114.60285f, -7.55f, 75.79716f, 85.55f, 255, 0, 1, 7);
            overlay(layers[check], 502.581909f, -18, 612.197266f, 32, 255, 0, 1, 4);
        } else {
        overlay(layers[topLeft], -19.136124, -7.55, 169.163879, 85.55, 255, 0, 1, 7);
        overlay(layers[topCurve], 169.347260, -7.55, 331.047302, 85.55, 255, 0, 1, 7);
        overlay(layers[topRight], 330.863922, -7.55, 666.863953, 85.55, 255, 0, 1, 7);
        overlay(layers[check], 502.581909, -17, 612.197266, 33, 255, 0, 1, 4);
        }
        glDisable(GL_DEPTH_TEST);
        glDepthRange(0,1);
    }

    void menu(Section type, unsigned elapsed, const std::function<void()>& drawModel, float fraction) {
        const bool dark = type == Section::singlePlayer || type == Section::multiplayer;
        const Layers& layers = dark ? single : other;
        if (!layers[pattern]) throw std::logic_error("Section textures are missing");
        const float base = dark ? 0.f : 128.f / 255;
        glClearColor(base, base, base, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        // The shared line0 material animates its vertical texture translation
        // over 3,500 ticks. Its matrix is centered on the texture midpoint.
        const float t = static_cast<float>((elapsed % 3500 + 1) % 3500) + fraction;
        constexpr float slope = 1.f / 35;
        const float position = prompt::detail::sample(t, {0, 0, slope}, {3500, 100, slope});
        const float offset = (position + 0.5f) - 0.5f;
        glViewport(0, 0, 640, 528);
        glEnable(GL_BLEND);
        glBindTexture(GL_TEXTURE_2D, layers[pattern]);
        glUniform4f(rect, -2.08125019f, -2.56060648f, 2.60625052f, 2.28787923f);
        glUniform2f(range, offset, offset + 160);
        glUniform1i(alpha, 255);
        render(dark ? 6 : 5);
        if (type == Section::singlePlayer && drawModel) {
            glViewport(0, 0, width, height);
            glDisable(GL_BLEND);
            drawModel();
            glViewport(0, 0, 640, 528);
            glEnable(GL_BLEND);
        }
        ribbons(layers, type == Section::options);
        glDisable(GL_BLEND);
    }

    // The same title_off_to_on track plays in both directions. The
    // backdrop stays fixed. The bottom ribbon is flipped vertically.
    void transition(unsigned sharpAlpha) {
        glViewport(0, 0, 640, 528);
        glEnable(GL_BLEND);
        overlay(artwork[blurredLogo], 0, 0, 608, 140);
        overlay(artwork[blurredBackground], 0, 140, 608, 456);
        overlay(artwork[pattern], -7.673111, -16, 615.673096, 464, 20, 0, 30);
        ribbons(artwork, false);
        if (sharpAlpha) {
            overlay(artwork[background], 0, 140, 608, 456, sharpAlpha);
            overlay(artwork[logo], 0, 0, 608, 140, sharpAlpha);
        }
        glDisable(GL_BLEND);
        glUniform4f(rect, -1, -1, 1, 1);
        glUniform2f(range, 0, 1);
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

TitleRenderer::TitleRenderer(const Title& title) : impl(std::make_unique<Impl>()) { impl->init(title); }
TitleRenderer::~TitleRenderer() = default;

Bytes TitleRenderer::draw(std::uint8_t blackAlpha, const std::function<void()>& drawPrompt, float elapsed) {
    const unsigned sharpAlpha = elapsed < 4 ? unsigned((elapsed + 1) * 51 + .5f) : 255;
    return compose(sharpAlpha, blackAlpha, drawPrompt);
}

Bytes TitleRenderer::drawMenu(float elapsed, const std::function<void()>& drawControls) {
    const unsigned sharpAlpha = elapsed < 4 ? unsigned((4 - elapsed) * 51 + .5f) : 0;
    return compose(sharpAlpha, 0, drawControls);
}

void TitleRenderer::loadSectionArt(const MenuResources& menuOther, const MenuResources& menuSingle) {
    impl->activate();
    impl->load(impl->other, menuOther);
    impl->load(impl->single, menuSingle);
}

Bytes TitleRenderer::drawSection(Section type, unsigned elapsed, std::uint8_t blackAlpha,
                                 const std::function<void()>& drawControls, const std::function<void()>& drawModel,
                                 float fraction) {
    if (type == Section::title) return compose(0, blackAlpha, drawControls);
    impl->activate();
    impl->target(impl->surface);
    if (type == Section::black) {
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
    } else {
        impl->menu(type, elapsed, drawModel, fraction);
    }
    return finish(blackAlpha, drawControls);
}

Bytes TitleRenderer::compose(unsigned sharpAlpha, std::uint8_t blackAlpha, const std::function<void()>& drawControls) {
    impl->activate();
    impl->target(impl->surface);
    glUniform4f(impl->rect, -1, -1, 1, 1);
    glUniform2f(impl->range, 0, 1);
    if (sharpAlpha < 255) {
        impl->transition(sharpAlpha);
    } else {
        glViewport(0, 0, width, 140);
        glBindTexture(GL_TEXTURE_2D, impl->artwork[Impl::logo]);
        impl->render(0);
        glViewport(0, 140, width, 316);
        glBindTexture(GL_TEXTURE_2D, impl->artwork[Impl::background]);
        impl->render(0);
    }
    return finish(blackAlpha, drawControls);
}

Bytes TitleRenderer::finish(std::uint8_t blackAlpha, const std::function<void()>& drawControls) {
    glUniform4f(impl->rect, -1, -1, 1, 1);
    glUniform2f(impl->range, 0, 1);
    glViewport(0, 0, width, height);
    if (drawControls) drawControls();
    glFramebufferRenderbuffer(GL_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,GL_RENDERBUFFER,0);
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
