#pragma once

namespace native::course::shaders {
constexpr auto vertex = R"glsl(#version 450 core
layout(location=0) in vec3 point;
layout(location=1) in vec3 normal;
layout(location=2) in vec2 coords[8];
layout(location=10) in vec4 pigment[2];

layout(location=12) in uint bone;
layout(std430,binding=0) readonly buffer Palette { vec4 rowsOfBones[]; };
layout(location=3) uniform vec4 projection;
layout(location=4) uniform vec4 mapping[16];
layout(location=20) uniform int sources[8];
layout(location=28) uniform vec3 sun;
layout(location=29) uniform vec3 sunlight;
layout(location=30) uniform vec3 ambient;
layout(location=31) uniform vec4 tint[2];
layout(location=33) uniform ivec3 properties[2];

out vec4 lit[2];
out vec3 uv[8];
float transform(vec3 v, vec4 m) {
    precise float n = v.x*m.x + v.y*m.y + v.z*m.z + m.w;
    return n;
}
vec3 unit(vec3 v) {
    precise float n=sqrt(v.x*v.x+v.y*v.y+v.z*v.z);
    return n>0.?v/n:v;
}
void main() {
    vec4 camera[3];
    for(int k=0;k<3;++k) camera[k]=rowsOfBones[3*bone+k];
    precise vec3 eye = vec3(transform(point,camera[0]),transform(point,camera[1]),transform(point,camera[2]));
    precise vec2 xy = eye.xy * projection.xy;
    precise float z = eye.z*projection.z + projection.w;
    // Preserve rounding at shared edges even where depth differences are tiny.
    precise vec4 clip;
    clip.xy = (xy*vec2(304,-228)-eye.z*vec2(304,228))*vec2(2./640.,2./528.) + eye.z;
    clip.z = (z*14092862. - eye.z*16777216.) / 16777216.;
    clip.w = -eye.z;
    gl_Position = clip;
    vec3 n = unit(vec3(transform(normal,vec4(camera[0].xyz,0)),
                       transform(normal,vec4(camera[1].xyz,0)),
                       transform(normal,vec4(camera[2].xyz,0))));
    for(int c=0;c<2;++c) {
        lit[c].rgb=properties[c].x!=0?pigment[c].rgb:tint[c].rgb;
        lit[c].a=properties[c].y!=0?pigment[c].a:tint[c].a;
        if(properties[c].z!=0) {
            float cosine=max(0.,dot(n,unit(sun-eye)));
            lit[c].rgb*=clamp(ambient+sunlight*cosine,0.,1.);
        }
    }
    for (int i=0; i<8; ++i) {
        vec3 v;
        int source=sources[i];
        if(source==8) v=vec3(unit(normal).xy,1.);
        else if(source==9) v=point;
        else if(source==10) v=vec3(n.xy,1.);
        else if(source==11) v=n;
        else v=vec3(coords[source],1.);
        precise vec2 pair;
        pair.x = transform(v,mapping[i*2]);
        pair.y = transform(v,mapping[i*2+1]);
        uv[i] = vec3(pair, source==9 ? -v.z : 1.);
    }
}
)glsl";

constexpr auto fragment = R"glsl(#version 450 core
layout(binding=0) uniform sampler2D layers[8];
layout(location=40) uniform int stageCount;
layout(location=41) uniform int coverage;
layout(location=42) uniform ivec4 initial[3];
layout(location=45) uniform ivec4 channels[4];
layout(location=49) uniform vec3 rows[6];
layout(location=55) uniform ivec4 sampleAt[16];
layout(location=71) uniform ivec4 rgbMix[16];
layout(location=87) uniform ivec4 alphaMix[16];
layout(location=103) uniform ivec4 modes[16];
layout(location=119) uniform ivec4 fixedColor[16];
layout(location=135) uniform ivec4 distortion[16];
in vec4 lit[2];
in vec3 uv[8];
out vec4 color;

ivec4 bytes(vec4 value) {
    return ivec4(round(clamp(value,0.,1.) * 255.));
}
ivec4 image(int index, int source, vec2 offset) {
    vec2 size = textureSize(layers[index],0);
    if(size.x==0. || size.y==0.) return ivec4(0,0,0,255);
    vec3 coord = uv[source];
    vec2 p = coord.xy/(coord.z!=0. ? coord.z : 1.);
    return bytes(texture(layers[index],(p*size+offset)/size));
}
ivec4 rearrange(ivec4 value, int index) {
    ivec4 key=channels[index];
    return ivec4(value[key.x],value[key.y],value[key.z],value[key.w]);
}
vec2 delta(ivec4 effect) {
    if (effect.x<0) return vec2(0);
    ivec3 pixel=image(effect.x,effect.y,vec2(0)).abg;
    for(int k=0;k<3;++k) if((effect.w&(1<<k))!=0) pixel[k]-=128;
    return vec2(dot(rows[effect.z],vec3(pixel)),dot(rows[effect.z+1],vec3(pixel)));
}

ivec4 palette[4], tex, tint, fixedTint;
ivec4 source(int rgb,int alpha) {
    ivec4 value;
    if(rgb<8) value=(rgb&1)!=0?palette[rgb/2].aaaa:palette[rgb/2];
    else if(rgb<10) value=rgb==8?tex:tex.aaaa;
    else if(rgb<12) value=rgb==10?tint:tint.aaaa;
    else if(rgb==14) value=fixedTint;
    else value=ivec4(rgb==12?255:rgb==13?128:0);
    if(alpha<4) value.a=palette[alpha].a;
    else value.a=alpha==4?tex.a:alpha==5?tint.a:alpha==6?fixedTint.a:0;
    return value;
}

// A layer blends two sources with endpoint-inclusive weights. Bias and
// scale apply before rounding, with separate color and alpha destinations.
ivec4 blend(ivec4 a,ivec4 b,ivec4 weight,ivec4 add,int mode,bool alpha) {
    int bias=mode&3, scale=mode>>4;
    bool subtract=(mode&4)!=0;
    ivec4 result;
    if(bias==3) {
        bvec4 pass;
        if(scale==3) pass=subtract?equal(a,b):greaterThan(a,b);
        else {
            ivec3 packedWeights=ivec3(1,scale>0?256:0,scale>1?65536:0);
            int left=a.x*packedWeights.x+a.y*packedWeights.y+a.z*packedWeights.z;
            int right=b.x*packedWeights.x+b.y*packedWeights.y+b.z*packedWeights.z;
            pass=bvec4(subtract?left==right:left>right);
        }
        if(alpha)pass.a=subtract?a.a==b.a:a.a>b.a;
        result=add+ivec4(pass)*weight;
    } else {
        int factor=scale==3?1:1<<scale;
        ivec4 w=weight+(weight>>7);
        ivec4 mixed=((a*256+(b-a)*w)*factor+(subtract?127:128))>>8;
        result=(add+(bias==1?128:bias==2?-128:0))*factor+(subtract?-mixed:mixed);
        if(scale==3)result>>=1;
    }
    return (mode&8)!=0?clamp(result,0,255):clamp(result,-1024,1023);
}
bool passes(int value,int comparison,int target) {
    if(comparison==0)return false;
    if(comparison==1)return value<target;
    if(comparison==2)return value==target;
    if(comparison==3)return value<=target;
    if(comparison==4)return value>target;
    if(comparison==5)return value!=target;
    return comparison==7||value>=target;
}
void main() {
    palette[0]=ivec4(255);
    for(int i=0;i<3;++i) palette[i+1]=initial[i];
    ivec4 result=ivec4(255);
    for(int i=0;i<stageCount;++i) {
        ivec4 layer=sampleAt[i];
        tex=layer.x<0?ivec4(255):rearrange(image(layer.x,layer.y,delta(distortion[i])),layer.w>>2);
        tint=layer.z<2?rearrange(bytes(lit[layer.z]),layer.w&3):ivec4(0);
        fixedTint=fixedColor[i];
        ivec4 c=rgbMix[i], a=alphaMix[i], mode=modes[i];
        ivec4 low=source(c.x,a.x)&255,high=source(c.y,a.y)&255;
        ivec4 w=source(c.z,a.z)&255,add=source(c.w,a.w);
        result.rgb=blend(low,high,w,add,mode.z,false).rgb;
        result.a=blend(low,high,w,add,mode.w,true).a;
        palette[mode.x].rgb=result.rgb;
        palette[mode.y].a=result.a;
    }
    result=clamp(result,0,255);
    bool first=passes(result.a,(coverage>>16)&7,coverage&255);
    bool second=passes(result.a,(coverage>>19)&7,(coverage>>8)&255);
    int logic=coverage>>22;
    if(!(logic==0?first&&second:logic==1?first||second:logic==2?first!=second:first==second)) discard;
    color=vec4(result)/255.;
}
)glsl";

constexpr auto screen = R"glsl(#version 450 core
void main() {
    vec2 corner = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(corner * 2. - 1., 0., 1.);
}
)glsl";

constexpr auto resolve = R"glsl(#version 450 core
layout(binding=0) uniform sampler2D scene;
layout(location=0) uniform float visible;
out vec4 color;

vec3 scanline(ivec2 p) {
    vec3 c = texelFetch(scene,p,0).rgb;
    return round(c*visible*255.)/255.;
}

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    int last = textureSize(scene,0).y-1;
    vec3 above = scanline(ivec2(p.x,max(0,p.y-1)));
    vec3 below = scanline(ivec2(p.x,min(last,p.y+1)));
    precise vec3 filtered = fma(below,vec3(14),fma(above,vec3(14),scanline(p)*36.));
    color = vec4(filtered/64.,1.);
}
)glsl";

}  // namespace native::course::shaders
