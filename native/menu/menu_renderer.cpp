#include "menu_renderer.hpp"
#include "../subframes/capture.hpp"

#define GL_GLEXT_PROTOTYPES
#include <GL/gl.h>
#include <GL/glext.h>

#include <algorithm>
#include <array>
#include <map>
#include <stdexcept>

namespace native::menu {
namespace {

constexpr auto vertexSource = R"(#version 450
layout(location=0) in vec4 point;
layout(location=1) in vec4 color;
layout(location=2) in float layer;
out vec2 uv;
out vec4 tint;
void main() {
    gl_Position = vec4(point.xy,-layer*(1.0/64.0),1);
    uv = point.zw;
    tint = color;
}
)";

// The color ramp and the opacity ramp each round separately. For partially
// transparent edges this differs from combining them into one float product.
constexpr auto fragmentSource = R"(#version 450
in vec2 uv;
in vec4 tint;
layout(location=0,index=0) out vec4 color;
layout(location=0,index=1) out vec4 blend;
layout(binding=0) uniform sampler2D image;
layout(binding=1) uniform sampler2D planeU;
layout(binding=2) uniform sampler2D planeV;
layout(location=0) uniform ivec4 dark;
layout(location=1) uniform ivec4 light;
layout(location=2) uniform ivec4 factor;
layout(location=3) uniform int paint;
layout(location=4) uniform bool cutout;
ivec4 channel(vec4 rgba) { return ivec4(round(clamp(rgba,0.0,1.0) * 255.0)); }
ivec4 ramp(ivec4 a, ivec4 b, ivec4 c) {
    ivec4 weight = c + (c >> 7);
    return (a * (256-weight) + b * weight + 128) >> 8;
}
ivec4 scale(ivec4 color, ivec4 weight) {
    return (color * (weight + (weight >> 7)) + 128) >> 8;
}
int samplePlane(sampler2D plane) {
    vec2 size = vec2(textureSize(plane,0));
    return int(round(texture(plane, (uv * size) / size).r * 255.0));
}
ivec4 movie() {
    int y = samplePlane(image);
    int u = samplePlane(planeU);
    int v = samplePlane(planeV);
    // Reduced channel gains are applied before saturation to dim previews.
    if(factor.r==127) {
        int red = y - 90 + ((v * 178 + 128) >> 8);
        int blue = y + 2 * (((u * 112 + 128) >> 8) - 57);
        int green = y + 67 - ((u * 43 + 127) >> 8) - ((v * 91 + 127) >> 8);
        return scale(factor,clamp(ivec4(red,green,blue,255),0,255));
    }
    int red = y - 180 + ((v * 360 + 128) >> 8);
    int blue = y + 2 * (((u * 227 + 128) >> 8) - 114);
    int green = y + 135 - ((u * 88 + 127) >> 8) - ((v * 183 + 127) >> 8);
    return clamp(ivec4(red,green,blue,255),0,255);
}
void main() {
    ivec4 value;
    if (paint == 1) {
        value = scale(factor, channel(tint));
    } else if (paint == 5) {
        value = scale(ramp(dark, light, movie()), channel(tint));
    } else {
        vec2 size = vec2(textureSize(image,0));
        ivec4 raw = channel(texture(image, (uv * size) / size));
        if (paint == 3) {
            value = scale(raw, factor);
        } else {
            value = ramp(dark, light, raw);
            if (paint == 4) value.a = raw.a;
            value = scale(value, paint == 2 ? factor : channel(tint));
        }
    }
    if (cutout && value.a == 0) discard;
    color = vec4(value) / 255.0;
    blend = vec4(0,0,0,color.a);
}
)";

void attach(GLuint program, GLenum kind, const char* src) {
    const auto shader = glCreateShader(kind);
    glShaderSource(shader, 1, &src, nullptr);
    glCompileShader(shader);
    GLint ok{};
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char error[2048]{};
        glGetShaderInfoLog(shader, sizeof(error), nullptr, error);
        glDeleteShader(shader);
        throw std::runtime_error(error);
    }
    glAttachShader(program, shader);
    glDeleteShader(shader);
}

struct Point {
    float x, y, u, v;
    std::array<float,4> color;
    float layer;
};

struct Image {
    GLuint id{};
    Image() { glCreateTextures(GL_TEXTURE_2D, 1, &id); }
    ~Image() { glDeleteTextures(1, &id); }
    Image(const Image&) = delete;
    Image& operator=(const Image&) = delete;
    void allocate(int width, int height, GLenum format) {
        glTextureStorage2D(id, 1, format, width, height);
    }
};

struct Batch {
    GLuint texture, sampler;
    Paint paint;
    Color low, high, factor;
    bool cutout;
    bool operator==(const Batch&) const = default;
};

int wrap(Wrap mode) {
    switch (mode) {
        case Wrap::repeat: return GL_REPEAT;
        case Wrap::mirror: return GL_MIRRORED_REPEAT;
        default: return GL_CLAMP_TO_EDGE;
    }
}

}  // namespace

struct Renderer::Data {
    const MenuResources& files;
    GLuint program{}, vao{}, buffer{};
    std::array<GLuint,10> samplers{};
    std::map<std::string, Image, std::less<>> images;
    std::array<Image,3> planes;
    int videoWidth{}, videoHeight{};
    std::vector<Point> points;
    struct Range {
        Batch batch;
        int first, count;
    };
    std::vector<Range> ranges;

    explicit Data(const MenuResources& resources) : files(resources) {}
    ~Data() {
        glDeleteSamplers(samplers.size(), samplers.data());
        glDeleteBuffers(1,&buffer);
        glDeleteVertexArrays(1,&vao);
        glDeleteProgram(program);
    }

    void init() {
        program = glCreateProgram();
        attach(program, GL_VERTEX_SHADER, vertexSource);
        attach(program, GL_FRAGMENT_SHADER, fragmentSource);
        glLinkProgram(program);
        GLint ok{};
        glGetProgramiv(program, GL_LINK_STATUS, &ok);
        if (!ok) {
            char error[2048]{};
            glGetProgramInfoLog(program, sizeof(error), nullptr, error);
            throw std::runtime_error(error);
        }
        glCreateVertexArrays(1,&vao);
        glCreateBuffers(1,&buffer);
        glVertexArrayVertexBuffer(vao, 0, buffer, 0, sizeof(Point));
        glEnableVertexArrayAttrib(vao,0);
        glEnableVertexArrayAttrib(vao,1);
        glVertexArrayAttribFormat(vao,0,4,GL_FLOAT,GL_FALSE,0);
        glVertexArrayAttribFormat(vao,1,4,GL_FLOAT,GL_FALSE,offsetof(Point,color));
        glVertexArrayAttribBinding(vao,0,0);
        glVertexArrayAttribBinding(vao,1,0);
        glEnableVertexArrayAttrib(vao,2);
        glVertexArrayAttribFormat(vao,2,1,GL_FLOAT,GL_FALSE,offsetof(Point,layer));
        glVertexArrayAttribBinding(vao,2,0);
        glCreateSamplers(samplers.size(), samplers.data());
        for (unsigned i=0;i<samplers.size();++i) {
            glSamplerParameteri(samplers[i],GL_TEXTURE_MIN_FILTER,i==9 ? GL_NEAREST : GL_LINEAR);
            glSamplerParameteri(samplers[i],GL_TEXTURE_MAG_FILTER,i==9 ? GL_NEAREST : GL_LINEAR);
            glSamplerParameteri(samplers[i],GL_TEXTURE_WRAP_S,wrap(Wrap(i%3)));
            glSamplerParameteri(samplers[i],GL_TEXTURE_WRAP_T,wrap(Wrap(i/3)));
        }
    }

    GLuint upload(const std::string& key, const Texture& tex) {
        if (tex.width <= 0 || tex.height <= 0 || tex.width > 4096 || tex.height > 4096 ||
            tex.rgba.size() != std::size_t(tex.width) * tex.height * 4)
            throw std::invalid_argument("Invalid menu image " + key);
        auto& img=images.try_emplace(key).first->second;
        img.allocate(tex.width,tex.height,GL_RGBA8);
        glTextureSubImage2D(img.id,0,0,0,tex.width,tex.height,GL_RGBA,GL_UNSIGNED_BYTE,tex.rgba.data());
        return img.id;
    }

    void font(const std::string& name,const Font& f) {
        for (std::size_t i=0;i<f.sheets.size();++i)
            upload("font/"+name+"#"+std::to_string(i),f.sheets[i]);
    }

    GLuint lookup(const std::string& key) {
        if (auto it=images.find(key);it!=images.end()) return it->second.id;
        return upload(key,decodeTpl(files.at(key)));
    }

    void prepare(std::span<const Quad> quads) {
        points.clear();
        ranges.clear();
        points.reserve(quads.size()*6);
        for (const auto& quad : quads) {
            const bool movie = quad.paint==Paint::movie;
            if (movie && !videoWidth) throw std::runtime_error("Menu video has no decoded frame");
            const auto texture = movie ? planes[0].id : quad.paint == Paint::solid ? 0u : lookup(quad.image);
            const auto sampler = samplers.at(movie ? 9 : int(quad.wrapU)+3*int(quad.wrapV));
            Batch next{texture,sampler,quad.paint,quad.low,quad.high,quad.multiply,quad.cutout};
            if (ranges.empty() || !(ranges.back().batch==next))
                ranges.push_back({next,static_cast<int>(points.size()),0});
            ranges.back().count += 6;
            for (int index : {0,1,2,0,2,3}) {
                const auto& v = quad.vertices[index];
                Point p{v.x,v.y,v.u,v.v,{},quad.layer+v.layerOffset};
                for (unsigned k=0;k<4;k++) p.color[k]=v.tint[k]/255.f;
                points.push_back(p);
            }
        }
    }
};

Renderer::Renderer(const MenuResources& resources, const Font& normal, const Font& extension)
    : data(std::make_unique<Data>(resources)) {
    data->init();
    data->font("kart_kanji_font.brfnt",normal);
    data->font("tt_kart_extension_font.brfnt",extension);
}

Renderer::~Renderer() = default;

void Renderer::setImage(const std::string& name,const Texture& texture) {
    if (auto* frame = subframes::recording; frame && frame->deferred) {
        frame->uploads.emplace_back([this, name, texture] { setImage(name, texture); });
        return;
    }
    data->images.erase(name);
    data->upload(name,texture);
}

void Renderer::setVideo(std::span<const std::uint8_t> y, std::span<const std::uint8_t> u,
                        std::span<const std::uint8_t> v, int width, int height) {
    if (width <= 0 || width > 4096 || height <= 0 || height > 4096 || (width & 1) || (height & 1) ||
        y.size()!=std::size_t(width)*height || u.size()!=y.size()/4 || v.size()!=u.size())
        throw std::invalid_argument("Incorrect menu video dimensions");
    if (auto* frame = subframes::recording; frame && frame->deferred) {
        frame->uploads.emplace_back([this, luma = Bytes(y.begin(), y.end()), blue = Bytes(u.begin(), u.end()),
                                     red = Bytes(v.begin(), v.end()), width, height] {
            setVideo(luma, blue, red, width, height);
        });
        return;
    }
    GLint alignment;
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    const bool resize = data->videoWidth != width || data->videoHeight != height;
    auto update=[&](unsigned i, int width,int height, const std::uint8_t* pixels) {
        auto& image=data->planes[i];
        if (resize) {
            Image replacement;
            replacement.allocate(width, height, GL_R8);
            std::swap(image.id, replacement.id);
        }
        glTextureSubImage2D(image.id,0,0,0,width,height,GL_RED,GL_UNSIGNED_BYTE,pixels);
    };
    update(0,width,height,y.data());
    update(1,width/2,height/2,u.data());
    update(2,width/2,height/2,v.data());
    glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
    data->videoWidth=width;
    data->videoHeight=height;
}

void Renderer::draw(std::span<const Quad> quads) {
    if (quads.empty()) return;
    if (auto* frame = subframes::recording) {
        frame->batches.push_back({this, DrawList(quads.begin(), quads.end())});
        return;
    }
    auto& d=*data;
    d.prepare(quads);
    GLint program{},vao{};
    glGetIntegerv(GL_CURRENT_PROGRAM,&program);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING,&vao);
    glUseProgram(d.program);
    glBindVertexArray(d.vao);
    glNamedBufferData(d.buffer,d.points.size()*sizeof(Point),d.points.data(),GL_STREAM_DRAW);
    glViewport(0,0,640,528);
    glDepthFunc(GL_LEQUAL);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC1_ALPHA,GL_ONE_MINUS_SRC1_ALPHA);
    if (d.videoWidth) {
        for (int i=1;i<=2;i++) {
            glBindTextureUnit(i,d.planes[i].id);
            glBindSampler(i,d.samplers[9]);
        }
    }
    for (const auto& range:d.ranges) {
        const auto& b=range.batch;
        glUniform4iv(0,1,b.low.data());
        glUniform4iv(1,1,b.high.data());
        glUniform4iv(2,1,b.factor.data());
        glUniform1i(3,static_cast<int>(b.paint));
        glUniform1i(4,b.cutout);
        glBindTextureUnit(0,b.texture);
        glBindSampler(0,b.sampler);
        glDrawArrays(GL_TRIANGLES,range.first,range.count);
    }
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
    for (int i=0;i<=2;i++) glBindSampler(i,0);
    glUseProgram(program);
    glBindVertexArray(vao);
    glViewport(0,0,608,456);
}
}  // namespace native::menu
