#include "glsl_legacy.h"
#include "shader.h"

#include <ctype.h>
#include <map>
#include <set>
#include <stdlib.h>
#include <string.h>
#include <vector>

namespace mgl_glsl {
namespace {

enum kind { IDENT, NUMBER, PUNCT, DIRECTIVE, END };

struct token {
    kind k;
    std::string text, pre;
};

std::vector<token> lex(const std::string &s)
{
    std::vector<token> out;
    std::string pre;
    size_t i = 0, n = s.size();
    bool line_start = true;
    while (i < n) {
        char c = s[i];
        if (c == '\n') {
            pre += c;
            ++i;
            line_start = true;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') {
            pre += c;
            ++i;
            continue;
        }
        if (c == '\\' && i + 1 < n && (s[i + 1] == '\n' || s[i + 1] == '\r')) {
            pre += c;
            ++i;
            continue;
        }
        if (c == '/' && i + 1 < n && s[i + 1] == '/') {
            size_t e = s.find('\n', i);
            if (e == std::string::npos) e = n;
            pre.append(s, i, e - i);
            i = e;
            continue;
        }
        if (c == '/' && i + 1 < n && s[i + 1] == '*') {
            size_t e = s.find("*/", i + 2);
            e = e == std::string::npos ? n : e + 2;
            pre.append(s, i, e - i);
            i = e;
            continue;
        }
        if (c == '#' && line_start) {
            size_t e = i;
            while (e < n && s[e] != '\n') {
                if (s[e] == '\\' && e + 1 < n && s[e + 1] == '\n') {
                    e += 2;
                } else if (s[e] == '\\' && e + 2 < n && s[e + 1] == '\r' && s[e + 2] == '\n') {
                    e += 3;
                } else if (s[e] == '/' && e + 1 < n && s[e + 1] == '*') {
                    size_t f = s.find("*/", e + 2);
                    e = f == std::string::npos ? n : f + 2;
                } else {
                    ++e;
                }
            }
            out.push_back({DIRECTIVE, s.substr(i, e - i), pre});
            pre.clear();
            i = e;
            continue;
        }
        line_start = false;
        size_t start = i;
        kind k;
        if (isalpha((unsigned char)c) || c == '_') {
            while (i < n && (isalnum((unsigned char)s[i]) || s[i] == '_')) ++i;
            k = IDENT;
        } else if (isdigit((unsigned char)c) || (c == '.' && i + 1 < n && isdigit((unsigned char)s[i + 1]))) {
            bool hex = c == '0' && i + 1 < n && (s[i + 1] == 'x' || s[i + 1] == 'X');
            while (i < n) {
                char d = s[i];
                if (isalnum((unsigned char)d) || d == '.') {
                    ++i;
                } else if (!hex && (d == '+' || d == '-') && (s[i - 1] == 'e' || s[i - 1] == 'E')) {
                    ++i;
                } else {
                    break;
                }
            }
            k = NUMBER;
        } else {
            ++i;
            k = PUNCT;
        }
        out.push_back({k, s.substr(start, i - start), pre});
        pre.clear();
    }
    out.push_back({END, "", pre});
    return out;
}

std::string directive_word(const std::string &text, size_t *after)
{
    size_t i = 1;
    while (i < text.size() && (text[i] == ' ' || text[i] == '\t')) ++i;
    size_t start = i;
    while (i < text.size() && (isalnum((unsigned char)text[i]) || text[i] == '_')) ++i;
    if (after) *after = i;
    return text.substr(start, i - start);
}

std::vector<std::string> words(const std::string &text)
{
    std::vector<std::string> out;
    size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && !(isalnum((unsigned char)text[i]) || text[i] == '_')) ++i;
        size_t start = i;
        while (i < text.size() && (isalnum((unsigned char)text[i]) || text[i] == '_')) ++i;
        if (i > start) out.push_back(text.substr(start, i - start));
    }
    return out;
}

enum role { INPUT, OUTPUT, UNIFORM, GLOBAL };

struct variable {
    const char *gl, *mgl, *type;
    int stage;
    role r;
    unsigned varying;
};

const variable variables[] = {
    {"gl_Vertex", "mgl_Vertex", "vec4", MGL_VERTEX, INPUT, 0},
    {"gl_Normal", "mgl_Normal", "vec3", MGL_VERTEX, INPUT, 0},
    {"gl_Color", "mgl_Color", "vec4", MGL_VERTEX, INPUT, 0},
    {"gl_SecondaryColor", "mgl_SecondaryColor", "vec4", MGL_VERTEX, INPUT, 0},
    {"gl_FogCoord", "mgl_FogCoord", "float", MGL_VERTEX, INPUT, 0},
    {"gl_MultiTexCoord0", "mgl_MultiTexCoord0", "vec4", MGL_VERTEX, INPUT, 0},
    {"gl_MultiTexCoord1", "mgl_MultiTexCoord1", "vec4", MGL_VERTEX, INPUT, 0},
    {"gl_MultiTexCoord2", "mgl_MultiTexCoord2", "vec4", MGL_VERTEX, INPUT, 0},
    {"gl_MultiTexCoord3", "mgl_MultiTexCoord3", "vec4", MGL_VERTEX, INPUT, 0},
    {"gl_MultiTexCoord4", "mgl_MultiTexCoord4", "vec4", MGL_VERTEX, INPUT, 0},
    {"gl_MultiTexCoord5", "mgl_MultiTexCoord5", "vec4", MGL_VERTEX, INPUT, 0},
    {"gl_MultiTexCoord6", "mgl_MultiTexCoord6", "vec4", MGL_VERTEX, INPUT, 0},
    {"gl_MultiTexCoord7", "mgl_MultiTexCoord7", "vec4", MGL_VERTEX, INPUT, 0},
    {"gl_FrontColor", "mgl_FrontColor", "vec4", MGL_VERTEX, OUTPUT, VARYING_FRONT_COLOR},
    {"gl_BackColor", "mgl_BackColor", "vec4", MGL_VERTEX, OUTPUT, VARYING_BACK_COLOR},
    {"gl_FrontSecondaryColor", "mgl_FrontSecondaryColor", "vec4", MGL_VERTEX, OUTPUT, VARYING_FRONT_SECONDARY},
    {"gl_BackSecondaryColor", "mgl_BackSecondaryColor", "vec4", MGL_VERTEX, OUTPUT, VARYING_BACK_SECONDARY},
    {"gl_TexCoord", "mgl_TexCoord", "vec4", MGL_VERTEX, OUTPUT, VARYING_TEXCOORD},
    {"gl_FogFragCoord", "mgl_FogFragCoord", "float", MGL_VERTEX, OUTPUT, VARYING_FOG},
    {"gl_ClipVertex", "mgl_ClipVertex", "vec4", MGL_VERTEX, GLOBAL, 0},
    {"gl_Color", "mgl_FrontColor", "vec4", MGL_FRAGMENT, INPUT, VARYING_FRONT_COLOR},
    {"gl_SecondaryColor", "mgl_FrontSecondaryColor", "vec4", MGL_FRAGMENT, INPUT, VARYING_FRONT_SECONDARY},
    {"gl_TexCoord", "mgl_TexCoord", "vec4", MGL_FRAGMENT, INPUT, VARYING_TEXCOORD},
    {"gl_FogFragCoord", "mgl_FogFragCoord", "float", MGL_FRAGMENT, INPUT, VARYING_FOG},
    {"gl_FragColor", "mgl_FragColor", "vec4", MGL_FRAGMENT, OUTPUT, 0},
};

const struct {
    unsigned bit;
    const char *name, *type;
} varyings[] = {
    {VARYING_FRONT_COLOR, "mgl_FrontColor", "vec4"},
    {VARYING_BACK_COLOR, "mgl_BackColor", "vec4"},
    {VARYING_FRONT_SECONDARY, "mgl_FrontSecondaryColor", "vec4"},
    {VARYING_BACK_SECONDARY, "mgl_BackSecondaryColor", "vec4"},
    {VARYING_TEXCOORD, "mgl_TexCoord", "vec4"},
    {VARYING_FOG, "mgl_FogFragCoord", "float"},
};

const char *const matrices[] = {"ModelViewMatrix", "ProjectionMatrix", "ModelViewProjectionMatrix", "TextureMatrix"};
const char *const matrix_forms[] = {"", "Inverse", "Transpose", "InverseTranspose"};

const struct {
    const char *name, *decl;
} uniform_decls[] = {
    {"mgl_NormalMatrix", "uniform mat3 mgl_NormalMatrix;"},
    {"mgl_TextureEnvColor", "uniform vec4 mgl_TextureEnvColor[8];"},
    {"mgl_ClipPlane", "uniform vec4 mgl_ClipPlane[8];"},
    {"mgl_ClipEnabled", "uniform vec4 mgl_ClipEnabled[8];"},
    {"mgl_DepthRange", "uniform vec4 mgl_DepthRange;"},
    {"mgl_Point", "uniform vec4 mgl_Point;"},
    {"mgl_FogColor", "uniform vec4 mgl_FogColor;"},
    {"mgl_FogParams", "uniform vec4 mgl_FogParams;"},
    {"mgl_LightModelAmbient", "uniform vec4 mgl_LightModelAmbient;"},
    {"mgl_LightAmbient", "uniform vec4 mgl_LightAmbient[8];"},
    {"mgl_LightDiffuse", "uniform vec4 mgl_LightDiffuse[8];"},
    {"mgl_LightSpecular", "uniform vec4 mgl_LightSpecular[8];"},
    {"mgl_LightPosition", "uniform vec4 mgl_LightPosition[8];"},
    {"mgl_LightHalfVector", "uniform vec4 mgl_LightHalfVector[8];"},
    {"mgl_LightSpotDirection", "uniform vec3 mgl_LightSpotDirection[8];"},
    {"mgl_LightSpot", "uniform vec4 mgl_LightSpot[8];"},
    {"mgl_LightAttenuation", "uniform vec4 mgl_LightAttenuation[8];"},
    {"mgl_FrontMaterialAmbient", "uniform vec4 mgl_FrontMaterialAmbient;"},
    {"mgl_FrontMaterialDiffuse", "uniform vec4 mgl_FrontMaterialDiffuse;"},
    {"mgl_FrontMaterialSpecular", "uniform vec4 mgl_FrontMaterialSpecular;"},
    {"mgl_FrontMaterialEmission", "uniform vec4 mgl_FrontMaterialEmission;"},
    {"mgl_FrontMaterialShininess", "uniform float mgl_FrontMaterialShininess;"},
    {"mgl_BackMaterialAmbient", "uniform vec4 mgl_BackMaterialAmbient;"},
    {"mgl_BackMaterialDiffuse", "uniform vec4 mgl_BackMaterialDiffuse;"},
    {"mgl_BackMaterialSpecular", "uniform vec4 mgl_BackMaterialSpecular;"},
    {"mgl_BackMaterialEmission", "uniform vec4 mgl_BackMaterialEmission;"},
    {"mgl_BackMaterialShininess", "uniform float mgl_BackMaterialShininess;"},
    {"mgl_AlphaRef", "uniform vec4 mgl_AlphaRef;"},
    {"mgl_NormalScale", "const float mgl_NormalScale = 1.0;"},
    {"mgl_EyePlaneS", "uniform vec4 mgl_EyePlaneS[8];"},
    {"mgl_EyePlaneT", "uniform vec4 mgl_EyePlaneT[8];"},
    {"mgl_EyePlaneR", "uniform vec4 mgl_EyePlaneR[8];"},
    {"mgl_EyePlaneQ", "uniform vec4 mgl_EyePlaneQ[8];"},
    {"mgl_ObjectPlaneS", "uniform vec4 mgl_ObjectPlaneS[8];"},
    {"mgl_ObjectPlaneT", "uniform vec4 mgl_ObjectPlaneT[8];"},
    {"mgl_ObjectPlaneR", "uniform vec4 mgl_ObjectPlaneR[8];"},
    {"mgl_ObjectPlaneQ", "uniform vec4 mgl_ObjectPlaneQ[8];"},
    {"mgl_PointAttenuation", "uniform vec4 mgl_PointAttenuation;"},
};

struct member {
    const char *name, *type, *expr;
};

struct block {
    const char *gl, *type_gl, *type_mgl, *function;
    bool array;
    std::vector<member> members;
};

const std::vector<block> &blocks()
{
    static const std::vector<block> list = {
        {"gl_DepthRange", "gl_DepthRangeParameters", "mgl_DepthRangeParameters", "mgl_depthRange", false,
         {{"near", "float", "mgl_DepthRange.x"}, {"far", "float", "mgl_DepthRange.y"}, {"diff", "float", "mgl_DepthRange.z"}}},
        {"gl_Point", "gl_PointParameters", "mgl_PointParameters", "mgl_point", false,
         {{"size", "float", "mgl_Point.x"},
          {"sizeMin", "float", "mgl_Point.y"},
          {"sizeMax", "float", "mgl_Point.z"},
          {"fadeThresholdSize", "float", "mgl_Point.w"},
          {"distanceConstantAttenuation", "float", "mgl_PointAttenuation.x"},
          {"distanceLinearAttenuation", "float", "mgl_PointAttenuation.y"},
          {"distanceQuadraticAttenuation", "float", "mgl_PointAttenuation.z"}}},
        {"gl_Fog", "gl_FogParameters", "mgl_FogParameters", "mgl_fog", false,
         {{"color", "vec4", "mgl_FogColor"},
          {"density", "float", "mgl_FogParams.x"},
          {"start", "float", "mgl_FogParams.y"},
          {"end", "float", "mgl_FogParams.z"},
          {"scale", "float", "mgl_FogParams.w"}}},
        {"gl_LightModel", "gl_LightModelParameters", "mgl_LightModelParameters", "mgl_lightModel", false,
         {{"ambient", "vec4", "mgl_LightModelAmbient"}}},
        {"gl_FrontMaterial", "gl_MaterialParameters", "mgl_MaterialParameters", "mgl_frontMaterial", false,
         {{"emission", "vec4", "mgl_FrontMaterialEmission"},
          {"ambient", "vec4", "mgl_FrontMaterialAmbient"},
          {"diffuse", "vec4", "mgl_FrontMaterialDiffuse"},
          {"specular", "vec4", "mgl_FrontMaterialSpecular"},
          {"shininess", "float", "mgl_FrontMaterialShininess"}}},
        {"gl_BackMaterial", "gl_MaterialParameters", "mgl_MaterialParameters", "mgl_backMaterial", false,
         {{"emission", "vec4", "mgl_BackMaterialEmission"},
          {"ambient", "vec4", "mgl_BackMaterialAmbient"},
          {"diffuse", "vec4", "mgl_BackMaterialDiffuse"},
          {"specular", "vec4", "mgl_BackMaterialSpecular"},
          {"shininess", "float", "mgl_BackMaterialShininess"}}},
        {"gl_LightSource", "gl_LightSourceParameters", "mgl_LightSourceParameters", "mgl_lightSource", true,
         {{"ambient", "vec4", "mgl_LightAmbient[$]"},
          {"diffuse", "vec4", "mgl_LightDiffuse[$]"},
          {"specular", "vec4", "mgl_LightSpecular[$]"},
          {"position", "vec4", "mgl_LightPosition[$]"},
          {"halfVector", "vec4", "mgl_LightHalfVector[$]"},
          {"spotDirection", "vec3", "mgl_LightSpotDirection[$]"},
          {"spotExponent", "float", "mgl_LightSpot[$].x"},
          {"spotCutoff", "float", "mgl_LightSpot[$].y"},
          {"spotCosCutoff", "float", "mgl_LightSpot[$].z"},
          {"constantAttenuation", "float", "mgl_LightAttenuation[$].x"},
          {"linearAttenuation", "float", "mgl_LightAttenuation[$].y"},
          {"quadraticAttenuation", "float", "mgl_LightAttenuation[$].z"}}},
        {"gl_FrontLightModelProduct", "gl_LightModelProducts", "mgl_LightModelProducts", "mgl_frontLightModelProduct", false,
         {{"sceneColor", "vec4", "(mgl_FrontMaterialEmission + mgl_FrontMaterialAmbient * mgl_LightModelAmbient)"}}},
        {"gl_BackLightModelProduct", "gl_LightModelProducts", "mgl_LightModelProducts", "mgl_backLightModelProduct", false,
         {{"sceneColor", "vec4", "(mgl_BackMaterialEmission + mgl_BackMaterialAmbient * mgl_LightModelAmbient)"}}},
        {"gl_FrontLightProduct", "gl_LightProducts", "mgl_LightProducts", "mgl_frontLightProduct", true,
         {{"ambient", "vec4", "(mgl_FrontMaterialAmbient * mgl_LightAmbient[$])"},
          {"diffuse", "vec4", "(mgl_FrontMaterialDiffuse * mgl_LightDiffuse[$])"},
          {"specular", "vec4", "(mgl_FrontMaterialSpecular * mgl_LightSpecular[$])"}}},
        {"gl_BackLightProduct", "gl_LightProducts", "mgl_LightProducts", "mgl_backLightProduct", true,
         {{"ambient", "vec4", "(mgl_BackMaterialAmbient * mgl_LightAmbient[$])"},
          {"diffuse", "vec4", "(mgl_BackMaterialDiffuse * mgl_LightDiffuse[$])"},
          {"specular", "vec4", "(mgl_BackMaterialSpecular * mgl_LightSpecular[$])"}}},
    };
    return list;
}

const block *find_block(const std::string &name)
{
    for (const block &b : blocks())
        if (name == b.gl) return &b;
    return nullptr;
}

const block *find_block_type(const std::string &name)
{
    for (const block &b : blocks())
        if (name == b.type_gl) return &b;
    return nullptr;
}

const struct {
    const char *from, *to;
} texture_functions[] = {
    {"texture1D", "texture"}, {"texture1DProj", "textureProj"}, {"texture1DLod", "textureLod"},
    {"texture1DProjLod", "textureProjLod"}, {"texture2D", "texture"}, {"texture2DProj", "textureProj"},
    {"texture2DLod", "textureLod"}, {"texture2DProjLod", "textureProjLod"}, {"texture3D", "texture"},
    {"texture3DProj", "textureProj"}, {"texture3DLod", "textureLod"}, {"texture3DProjLod", "textureProjLod"},
    {"textureCube", "texture"}, {"textureCubeLod", "textureLod"}, {"texture2DRect", "mgl_rect"},
    {"texture2DRectProj", "mgl_rectProj"}, {"texture2DLodEXT", "textureLod"}, {"texture2DProjLodEXT", "textureProjLod"},
    {"textureCubeLodEXT", "textureLod"}, {"texture1DGradARB", "textureGrad"}, {"texture1DProjGradARB", "textureProjGrad"},
    {"texture2DGradARB", "textureGrad"}, {"texture2DProjGradARB", "textureProjGrad"}, {"texture3DGradARB", "textureGrad"},
    {"texture3DProjGradARB", "textureProjGrad"}, {"textureCubeGradARB", "textureGrad"},
    {"texture2DRectGradARB", "mgl_rectGrad"}, {"texture2DRectProjGradARB", "mgl_rectProjGrad"},
    {"texture2DGradEXT", "textureGrad"}, {"texture2DProjGradEXT", "textureProjGrad"}, {"textureCubeGradEXT", "textureGrad"},
    {"shadow1D", "mgl_shadow"}, {"shadow2D", "mgl_shadow"}, {"shadow2DRect", "mgl_shadowRect"},
    {"shadow1DProj", "mgl_shadowProj"}, {"shadow2DProj", "mgl_shadowProj"}, {"shadow2DRectProj", "mgl_shadowRectProj"},
    {"shadow1DLod", "mgl_shadowLod"}, {"shadow2DLod", "mgl_shadowLod"}, {"shadow1DProjLod", "mgl_shadowProjLod"},
    {"shadow2DProjLod", "mgl_shadowProjLod"}, {"shadow2DGradARB", "mgl_shadowGrad"},
    {"shadow2DProjGradARB", "mgl_shadowProjGrad"}, {"shadow1DGradARB", "mgl_shadowGrad"},
    {"shadow1DProjGradARB", "mgl_shadowProjGrad"}, {"shadow2DRectGradARB", "mgl_shadowRectGrad"},
    {"shadow2DRectProjGradARB", "mgl_shadowRectProjGrad"}, {"noise1", "mgl_noise1"}, {"noise2", "mgl_noise2"},
    {"noise3", "mgl_noise3"}, {"noise4", "mgl_noise4"}, {"mgl_fetch4", "mgl_fetch4"},
};

/* what EXT_gpu_shader4 adds to texture1D, shadow2D and so on, for shaders that ask for it */
const struct {
    const char *from, *texture, *rect, *shadow, *shadow_rect;
} shader4_endings[] = {
    {"", "texture", "mgl_rect", "mgl_shadow", "mgl_shadowRect"},
    {"Lod", "textureLod", nullptr, "mgl_shadowLod", nullptr},
    {"Offset", "textureOffset", "mgl_rectOffset", "mgl_shadowOffset", "mgl_shadowRectOffset"},
    {"ProjOffset", "textureProjOffset", "mgl_rectProjOffset", "mgl_shadowProjOffset", "mgl_shadowRectProjOffset"},
    {"LodOffset", "textureLodOffset", nullptr, "mgl_shadowLodOffset", nullptr},
    {"ProjLodOffset", "textureProjLodOffset", nullptr, "mgl_shadowProjLodOffset", nullptr},
    {"Grad", "textureGrad", "mgl_rectGrad", "mgl_shadowGrad", "mgl_shadowRectGrad"},
    {"ProjGrad", "textureProjGrad", "mgl_rectProjGrad", "mgl_shadowProjGrad", "mgl_shadowRectProjGrad"},
    {"GradOffset", "textureGradOffset", "mgl_rectGradOffset", "mgl_shadowGradOffset", "mgl_shadowRectGradOffset"},
    {"ProjGradOffset", "textureProjGradOffset", "mgl_rectProjGradOffset", "mgl_shadowProjGradOffset", "mgl_shadowRectProjGradOffset"},
};

const char *shader4_function(const std::string &name)
{
    static const char *const sizes[] = {"1D", "2D", "3D", "Cube", "1DArray", "2DArray"};
    if (name == "textureSize2DRect") return "mgl_rectSize";
    if (name == "texelFetch2DRect") return "mgl_rectFetch";
    if (name == "texelFetch2DRectOffset") return "mgl_rectFetchOffset";
    if (name == "textureSizeBuffer") return "textureSize";
    if (name == "texelFetchBuffer") return "texelFetch";
    for (const char *z : sizes) {
        std::string size = z;
        if (name == "textureSize" + size) return "textureSize";
        if (name == "texelFetch" + size && size != "Cube") return "texelFetch";
        if (name == "texelFetch" + size + "Offset" && size != "Cube") return "texelFetchOffset";
        for (const auto &e : shader4_endings) {
            if (name == "texture" + size + e.from) return e.texture;
            if (size != "3D" && name == "shadow" + size + e.from) return e.shadow;
        }
    }
    for (const auto &e : shader4_endings) {
        if (name == std::string("texture2DRect") + e.from) return e.rect;
        if (name == std::string("shadow2DRect") + e.from) return e.shadow_rect;
    }
    return nullptr;
}

const char *const later_names[] = {
    "texture", "textureProj", "textureLod", "textureOffset", "texelFetch", "texelFetchOffset", "textureProjOffset",
    "textureLodOffset", "textureProjLod", "textureProjLodOffset", "textureGrad", "textureGradOffset",
    "textureProjGrad", "textureProjGradOffset", "textureSize", "textureQueryLod", "round", "roundEven", "trunc",
    "sinh", "cosh", "tanh", "asinh", "acosh", "atanh", "isnan", "isinf", "modf", "determinant", "inverse",
    "floatBitsToInt", "floatBitsToUint", "intBitsToFloat", "uintBitsToFloat", "layout", "uint", "uvec2", "uvec3",
    "uvec4", "flat", "smooth", "noperspective", "patch", "sample", "subroutine", "isampler1D", "isampler2D",
    "isampler3D", "isamplerCube", "usampler1D", "usampler2D", "usampler3D", "usamplerCube", "sampler1DArray",
    "sampler2DArray", "isampler1DArray", "isampler2DArray", "usampler1DArray", "usampler2DArray",
    "sampler1DArrayShadow", "sampler2DArrayShadow", "samplerCubeShadow", "samplerBuffer", "isamplerBuffer",
    "usamplerBuffer", "sampler2DMS", "isampler2DMS", "usampler2DMS", "sampler2DMSArray", "isampler2DMSArray",
    "usampler2DMSArray", "isampler2DRect", "usampler2DRect", "EmitVertex", "EndPrimitive", "samplerCubeArray",
    "isamplerCubeArray", "usamplerCubeArray", "samplerCubeArrayShadow", "image1D", "image2D", "image3D", "image2DRect",
    "imageCube", "imageBuffer", "image1DArray", "image2DArray", "imageCubeArray", "image2DMS", "image2DMSArray", "iimage2D",
    "uimage2D", "common", "partition", "active", "filter", "case", "dmat2", "dmat3", "dmat4", "dmat2x2", "dmat2x3", "dmat2x4",
    "dmat3x2", "dmat3x3", "dmat3x4", "dmat4x2", "dmat4x3", "dmat4x4",
};

/* words of Vulkan's GLSL, which glslang reads, and not of OpenGL's */
const char *const vulkan_names[] = {
    "sampler", "samplerShadow", "texture1D", "texture2D", "texture3D", "textureCube", "texture1DArray", "texture2DArray",
    "textureCubeArray", "texture2DRect", "textureBuffer", "texture2DMS", "texture2DMSArray", "itexture1D", "itexture2D",
    "itexture3D", "itextureCube", "itexture1DArray", "itexture2DArray", "itextureCubeArray", "itexture2DRect",
    "itextureBuffer", "itexture2DMS", "itexture2DMSArray", "utexture1D", "utexture2D", "utexture3D", "utextureCube",
    "utexture1DArray", "utexture2DArray", "utextureCubeArray", "utexture2DRect", "utextureBuffer", "utexture2DMS",
    "utexture2DMSArray", "subpassInput", "subpassInputMS", "isubpassInput", "isubpassInputMS", "usubpassInput",
    "usubpassInputMS", "attachmentEXT", "iattachmentEXT", "uattachmentEXT", "samplerExternalOES", "debugPrintfEXT", "shared",
    "superp",
};

const char renamed[] = "_mgl";

const char *const gpu_shader4_names[] = {
    "uint", "uvec2", "uvec3", "uvec4", "flat", "noperspective", "isampler1D", "isampler2D", "isampler3D", "isamplerCube",
    "usampler1D", "usampler2D", "usampler3D", "usamplerCube", "sampler1DArray", "sampler2DArray", "isampler1DArray",
    "isampler2DArray", "usampler1DArray", "usampler2DArray", "sampler1DArrayShadow", "sampler2DArrayShadow",
    "samplerCubeShadow", "samplerBuffer", "isamplerBuffer", "usamplerBuffer", "isampler2DRect", "usampler2DRect",
};

const char *const texture_array_names[] = {"sampler1DArray", "sampler2DArray", "sampler1DArrayShadow", "sampler2DArrayShadow"};

const char *const stripped_extensions[] = {
    "GL_ARB_shader_texture_lod", "GL_ARB_texture_rectangle", "GL_EXT_gpu_shader4", "GL_ARB_draw_buffers",
    "GL_EXT_draw_buffers2", "GL_ATI_draw_buffers", "GL_EXT_shadow_funcs", "GL_EXT_texture_array",
    "GL_ARB_texture_query_lod", "GL_EXT_bindable_uniform", "GL_EXT_shadow_samplers", "GL_EXT_shader_texture_lod",
};

/* extensions that Apple's compiler defines and glslang does not */
const char *const defined_extensions[] = {"GL_EXT_gpu_shader4", "GL_EXT_bindable_uniform", "GL_ARB_draw_buffers"};

const char *const qualifiers[] = {"varying", "attribute", "uniform", "in", "out", "centroid", "invariant", "flat",
                                  "smooth", "noperspective", "const", "highp", "mediump", "lowp"};

bool listed(const char *const *list, size_t count, const std::string &name)
{
    for (size_t k = 0; k < count; ++k)
        if (name == list[k]) return true;
    return false;
}

#define LISTED(list, name) listed(list, sizeof(list) / sizeof(list[0]), name)

int parse_version(const std::vector<token> &t, std::string *profile)
{
    for (const token &x : t) {
        if (x.k != DIRECTIVE) continue;
        size_t after;
        if (directive_word(x.text, &after) != "version") continue;
        std::vector<std::string> w = words(x.text.substr(after));
        if (profile && w.size() > 1) *profile = w[1];
        return w.empty() ? 110 : atoi(w[0].c_str());
    }
    return 110;
}


/* The lookups of EXT_gpu_shader4 in rectangles and of depths, and those with an offset, which needn't be a constant there.
   "more" leaves out what wrapper_source has itself. */
std::string shader4_source(const std::string &name, int stage, bool more)
{
    static const struct {
        const char *sampler, *coordinate, *move, *step, *place, *size;
    } depths[] = {
        {"sampler1DShadow", "vec3", "float", "int", "x", ""}, {"sampler2DShadow", "vec3", "vec2", "ivec2", "xy", ""},
        {"sampler1DArrayShadow", "vec3", "float", "int", "x", ".x"}, {"sampler2DArrayShadow", "vec4", "vec2", "ivec2", "xy", ".xy"},
        {"samplerCubeShadow", "vec4", "vec3", nullptr, nullptr, nullptr},
    };
    auto has = [&](const char *part) { return name.find(part) != std::string::npos; };
    const bool shadow = has("shadow"), proj = has("Proj"), lod = has("Lod"), grad = has("Grad"), offset = has("Offset");
    const std::string call = lod ? "textureLod" : grad ? "textureGrad" : "texture";
    std::string out;
    if (has("mgl_rect") || has("Rect")) {
        for (const char *kind : {"", "i", "u"}) {
            if (*kind ? shadow : more) continue;
            for (int parts = proj ? 3 : 2; parts <= (proj ? 4 : 2); ++parts) {
                if (shadow && parts == 3) continue;
                const std::string divide = !proj ? "" : parts == 3 ? " / c.z" : " / c.w";
                std::string type = kind, place = shadow ? "vec3(p, c.z" + divide + ")" : "p";
                out += type + "vec4 " + name + "(" + type + (shadow ? "sampler2DShadow" : "sampler2D") + " s, vec" +
                       std::to_string(parts + (shadow && !proj)) + " c" + (grad ? ", vec2 x, vec2 y" : "") + (offset ? ", ivec2 o" : "") +
                       ")\n{\n    vec2 z = vec2(textureSize(s, 0)), p = (c.xy" + divide + (offset ? " + vec2(o)" : "") + ") / z;\n    return " +
                       (shadow ? "mgl_DepthColor(" : "") + call + "(s, " + place + (grad ? ", x / z, y / z)" : ")") + (shadow ? ");\n}\n" : ";\n}\n");
            }
        }
        return out;
    }
    for (const auto &d : depths) {
        const bool one = d.size && !*d.size, flat = !strcmp(d.coordinate, "vec3");
        if ((more && one) || (proj && !one) || (lod && !flat) || (offset && !d.step)) continue;
        const std::string move = d.move;
        for (int bias = 0; bias <= (stage == MGL_FRAGMENT && !lod && !grad && flat); ++bias) {
            out += "vec4 " + name + "(" + d.sampler + " s, " + (proj ? "vec4" : d.coordinate) + " c" + (lod ? ", float l" : "") +
                   (grad ? ", " + move + " x, " + move + " y" : "") + (offset ? std::string(", ") + d.step + " o" : "") +
                   (bias ? ", float b" : "") + ")\n{\n" + (proj ? "    c.xyz /= c.w;\n" : "");
            if (offset)
                out += std::string("    c.") + d.place + " += " + move + "(o) / " + move + "(textureSize(s, " + (lod ? "int(l)" : "0") + ")" +
                       d.size + ");\n";
            out += "    return mgl_DepthColor(" + call + "(s, c" + (proj ? ".xyz" : "") + (lod ? ", l" : "") + (grad ? ", x, y" : "") +
                   (bias ? ", b" : "") + "));\n}\n";
        }
    }
    return out;
}

std::string wrapper_source(const std::string &name, int stage)
{
    static const char *const samplers[][2] = {{"sampler1DShadow", "vec3"}, {"sampler2DShadow", "vec3"}};
    if (name == "mgl_rect") return "vec4 mgl_rect(sampler2D s, vec2 c) { return texture(s, c / vec2(textureSize(s, 0))); }\n";
    if (name == "mgl_rectProj")
        return "vec4 mgl_rectProj(sampler2D s, vec3 c) { return texture(s, c.xy / c.z / vec2(textureSize(s, 0))); }\n"
               "vec4 mgl_rectProj(sampler2D s, vec4 c) { return texture(s, c.xy / c.w / vec2(textureSize(s, 0))); }\n";
    if (name == "mgl_rectGrad")
        return "vec4 mgl_rectGrad(sampler2D s, vec2 c, vec2 x, vec2 y)\n"
               "{\n    vec2 z = vec2(textureSize(s, 0));\n    return textureGrad(s, c / z, x / z, y / z);\n}\n";
    if (name == "mgl_rectProjGrad")
        return "vec4 mgl_rectProjGrad(sampler2D s, vec3 c, vec2 x, vec2 y)\n"
               "{\n    vec2 z = vec2(textureSize(s, 0));\n    return textureGrad(s, c.xy / c.z / z, x / z, y / z);\n}\n"
               "vec4 mgl_rectProjGrad(sampler2D s, vec4 c, vec2 x, vec2 y)\n"
               "{\n    vec2 z = vec2(textureSize(s, 0));\n    return textureGrad(s, c.xy / c.w / z, x / z, y / z);\n}\n";
    if (name == "mgl_rectSize" || name == "mgl_rectFetch" || name == "mgl_rectFetchOffset") {
        std::string out;
        for (std::string kind : {"", "i", "u"}) {
            const std::string sampler = "(" + kind + "sampler2D s";
            if (name == "mgl_rectSize") out += "ivec2 mgl_rectSize" + sampler + ", int l) { return textureSize(s, l); }\n"
                                               "ivec2 mgl_rectSize" + sampler + ") { return textureSize(s, 0); }\n";
            else if (name == "mgl_rectFetch") out += kind + "vec4 mgl_rectFetch" + sampler + ", ivec2 c) { return texelFetch(s, c, 0); }\n";
            else out += kind + "vec4 mgl_rectFetchOffset" + sampler + ", ivec2 c, ivec2 o) { return texelFetch(s, c + o, 0); }\n";
        }
        return out;
    }
    if (name == "mgl_shadowRect")
        return "vec4 mgl_shadowRect(sampler2DShadow s, vec3 c)\n"
               "{\n    return mgl_DepthColor(texture(s, vec3(c.xy / vec2(textureSize(s, 0)), c.z)));\n}\n";
    if (name == "mgl_shadowRectProj")
        return "vec4 mgl_shadowRectProj(sampler2DShadow s, vec4 c)\n"
               "{\n    vec3 p = c.xyz / c.w;\n    return mgl_DepthColor(texture(s, vec3(p.xy / vec2(textureSize(s, 0)), p.z)));\n}\n";
    if (name == "mgl_shadow" || name == "mgl_shadowProj") {
        bool proj = name == "mgl_shadowProj";
        std::string out;
        for (const auto &s : samplers) {
            std::string coord = proj ? "vec4" : s[1], call = proj ? "textureProj" : "texture";
            out += "vec4 " + name + "(" + s[0] + " s, " + coord + " c) { return mgl_DepthColor(" + call + "(s, c)); }\n";
            if (stage == MGL_FRAGMENT)
                out += "vec4 " + name + "(" + s[0] + " s, " + coord + " c, float b) { return mgl_DepthColor(" + call +
                       "(s, c, b)); }\n";
        }
        return out;
    }
    if (name == "mgl_fetch4")
        return "vec4 mgl_fetch4(sampler2D s, vec2 c)\n{\n    ivec2 last = textureSize(s, 0) - 1, at = ivec2(floor(c * vec2(last + 1)));\n"
               "    ivec2 a = clamp(at, ivec2(0), last), b = clamp(at + 1, ivec2(0), last);\n"
               "    return vec4(texelFetch(s, ivec2(b.x, a.y), 0).x, texelFetch(s, ivec2(a.x, b.y), 0).x, texelFetch(s, b, 0).x,\n"
               "                texelFetch(s, a, 0).x);\n}\n";
    if (name == "mgl_shadowLod")
        return "vec4 mgl_shadowLod(sampler1DShadow s, vec3 c, float l) { return mgl_DepthColor(textureLod(s, c, l)); }\n"
               "vec4 mgl_shadowLod(sampler2DShadow s, vec3 c, float l) { return mgl_DepthColor(textureLod(s, c, l)); }\n";
    if (name == "mgl_shadowProjLod")
        return "vec4 mgl_shadowProjLod(sampler1DShadow s, vec4 c, float l) { return mgl_DepthColor(textureProjLod(s, c, l)); }\n"
               "vec4 mgl_shadowProjLod(sampler2DShadow s, vec4 c, float l) { return mgl_DepthColor(textureProjLod(s, c, l)); }\n";
    if (name == "mgl_shadowGrad")
        return "vec4 mgl_shadowGrad(sampler1DShadow s, vec3 c, float x, float y) { return mgl_DepthColor(textureGrad(s, c, x, y)); }\n"
               "vec4 mgl_shadowGrad(sampler2DShadow s, vec3 c, vec2 x, vec2 y) { return mgl_DepthColor(textureGrad(s, c, x, y)); }\n";
    if (name == "mgl_shadowProjGrad")
        return "vec4 mgl_shadowProjGrad(sampler1DShadow s, vec4 c, float x, float y) { return mgl_DepthColor(textureProjGrad(s, c, x, y)); }\n"
               "vec4 mgl_shadowProjGrad(sampler2DShadow s, vec4 c, vec2 x, vec2 y) { return mgl_DepthColor(textureProjGrad(s, c, x, y)); }\n";
    if (name == "mgl_noise1")
        return "float mgl_noise1(float x) { return 0.0; }\nfloat mgl_noise1(vec2 x) { return 0.0; }\n"
               "float mgl_noise1(vec3 x) { return 0.0; }\nfloat mgl_noise1(vec4 x) { return 0.0; }\n";
    if (name == "mgl_noise2")
        return "vec2 mgl_noise2(float x) { return vec2(0.0); }\nvec2 mgl_noise2(vec2 x) { return vec2(0.0); }\n"
               "vec2 mgl_noise2(vec3 x) { return vec2(0.0); }\nvec2 mgl_noise2(vec4 x) { return vec2(0.0); }\n";
    if (name == "mgl_noise3")
        return "vec3 mgl_noise3(float x) { return vec3(0.0); }\nvec3 mgl_noise3(vec2 x) { return vec3(0.0); }\n"
               "vec3 mgl_noise3(vec3 x) { return vec3(0.0); }\nvec3 mgl_noise3(vec4 x) { return vec3(0.0); }\n";
    if (name == "mgl_noise4")
        return "vec4 mgl_noise4(float x) { return vec4(0.0); }\nvec4 mgl_noise4(vec2 x) { return vec4(0.0); }\n"
               "vec4 mgl_noise4(vec3 x) { return vec4(0.0); }\nvec4 mgl_noise4(vec4 x) { return vec4(0.0); }\n";
    return "";
}

void names_in(const std::string &text, std::set<std::string> &out)
{
    size_t at = 0;
    while ((at = text.find("mgl_", at)) != std::string::npos) {
        if (at > 0 && (isalnum((unsigned char)text[at - 1]) || text[at - 1] == '_')) {
            at += 4;
            continue;
        }
        size_t e = at;
        while (e < text.size() && (isalnum((unsigned char)text[e]) || text[e] == '_')) ++e;
        out.insert(text.substr(at, e - at));
        at = e;
    }
}

std::string uniform_decl(const std::string &name)
{
    for (const auto &u : uniform_decls)
        if (name == u.name) return u.decl;
    for (const char *m : matrices)
        for (const char *form : matrix_forms)
            if (name == std::string("mgl_") + m + form)
                return std::string("uniform mat4 ") + name + (strcmp(m, "TextureMatrix") ? ";" : "[8];");
    return "";
}

class rewriter {
public:
    rewriter(int stage, const std::string &source, unsigned extra);
    std::string run();
    stage_info info;

private:
    int stage_;
    unsigned extra_;
    int version_ = 110;
    bool compat_ = false;
    bool gpu_shader4_ = false;
    bool texture_array_ = false;
    bool bindable_ = false;
    bool has_main_ = false;
    bool frag_data_dynamic_ = false;
    bool writes_position_ = false;
    bool invariant_position_ = false;
    std::vector<token> toks_;
    std::set<std::string> inputs_, outputs_, globals_, wrappers_, block_types_, block_functions_, functions_;
    std::set<int> frag_data_;

public:
    std::set<std::string> rect_;
    std::string matrix_copies_;
    unsigned idle_ = 0;

private:

    std::string expression(size_t a, size_t b);
    bool is_later(const std::string &name) const;
    std::string ident(size_t &k, size_t end);
    std::string directive(const token &t);
    std::string bindable(size_t &k, size_t end);
    size_t match(size_t open, size_t end) const;
    bool redeclaration(size_t k, size_t end, size_t *stop) const;
    std::string matrix_array(size_t k, size_t end, size_t *stop);
    void merge(const rewriter &o);
    const char *color0() const;
    bool writes_colors() const;
    std::string epilogue() const;
    std::string blocks_source() const;
};

rewriter::rewriter(int stage, const std::string &source, unsigned extra) : stage_(stage), extra_(extra)
{
    toks_ = lex(source);
    std::string profile;
    version_ = parse_version(toks_, &profile);
    compat_ = profile == "compatibility";
    for (size_t k = 0; k < toks_.size(); ++k) {
        const token &t = toks_[k];
        size_t after = 0;
        if (t.k == DIRECTIVE && directive_word(t.text, &after) == "extension" &&
            (t.text.find("GL_EXT_gpu_shader4") != std::string::npos || (words(t.text.substr(after) + " none")[0] == "all")))
            gpu_shader4_ = true;
        if (t.k == DIRECTIVE && directive_word(t.text, nullptr) == "extension" && t.text.find("GL_EXT_texture_array") != std::string::npos)
            texture_array_ = true;
        if (t.k == DIRECTIVE && directive_word(t.text, nullptr) == "extension" &&
            t.text.find("GL_EXT_bindable_uniform") != std::string::npos)
            bindable_ = true;
        if (t.k != IDENT) continue;
        if (k && toks_[k - 1].k == IDENT && toks_[k - 1].text != "return" && toks_[k - 1].text != "else" && toks_[k + 1].text == "(")
            functions_.insert(t.text);
        if (t.text == "main") has_main_ = true;
        if (t.text == "gl_FragData" && !(k + 3 < toks_.size() && toks_[k + 1].text == "[" && toks_[k + 2].k == NUMBER &&
                                         toks_[k + 3].text == "]" && atoi(toks_[k + 2].text.c_str()) < 8))
            frag_data_dynamic_ = true;
    }
    info.version = version_;
}

size_t rewriter::match(size_t open, size_t end) const
{
    const std::string &o = toks_[open].text;
    std::string c = o == "[" ? "]" : o == "(" ? ")" : "}";
    int depth = 0;
    for (size_t k = open; k < end; ++k) {
        if (toks_[k].k != PUNCT) continue;
        if (toks_[k].text == o) ++depth;
        else if (toks_[k].text == c && --depth == 0) return k;
    }
    return end;
}

/* Metal has no arrays of matrices between shaders, so the columns travel on their own. */
std::string rewriter::matrix_array(size_t k, size_t end, size_t *stop)
{
    const char *direction = stage_ == MGL_VERTEX ? "out" : "in";
    std::string before;
    bool varying = false;
    size_t j = k;
    for (; j < end && toks_[j].k == IDENT; ++j) {
        const std::string &t = toks_[j].text;
        if (t == "varying" || t == direction) varying = true;
        else if (t == "centroid" || t == "smooth" || t == "noperspective") before += t + " ";
        else if (t != "highp" && t != "mediump" && t != "lowp") break;
    }
    if (!varying || j + 2 >= end || toks_[j].text.compare(0, 3, "mat") || toks_[j + 1].k != IDENT || toks_[j + 2].text != "[") return "";
    const std::string &type = toks_[j].text, &name = toks_[j + 1].text;
    size_t e = match(j + 2, end);
    if (type.size() < 4 || e + 1 >= end || toks_[e + 1].text != ";") return "";
    std::string count, columns(1, type[3]), rows(1, type.back());
    for (size_t i = j + 3; i < e; ++i) count += toks_[i].pre + toks_[i].text;
    if (count.empty()) return "";
    std::string own = "mgl_columns_" + name, total = columns + " * (" + count + ")";
    std::string from = own + "[i]", to = name + "[i / " + columns + "][i % " + columns + "]";
    if (stage_ == MGL_VERTEX) from.swap(to);
    matrix_copies_ += "#ifdef mgl_has_" + name + "\n    for (int i = 0; i < " + total + "; ++i) " + to + " = " + from + ";\n#endif\n";
    *stop = e + 1;
    return type + " " + name + "[" + count + "]; " + before + direction + " vec" + rows + " " + own + "[" + total + "];\n#define mgl_has_" + name + "\n";
}

bool rewriter::redeclaration(size_t k, size_t end, size_t *stop) const
{
    size_t j = k;
    bool qualified = false;
    while (j < end && toks_[j].k == IDENT && LISTED(qualifiers, toks_[j].text)) {
        qualified = true;
        ++j;
    }
    if (!qualified || j + 1 >= end || toks_[j].k != IDENT || toks_[j + 1].k != IDENT) return false;
    if (toks_[j + 1].text.compare(0, 3, "gl_") || toks_[j + 1].text == "gl_Position") return false;
    size_t e = j + 2;
    if (e < end && toks_[e].text == "[") e = match(e, end) + 1;
    if (e >= end || toks_[e].text != ";") return false;
    *stop = e;
    return true;
}

bool rewriter::is_later(const std::string &name) const
{
    return version_ < 130 && !compat_ && LISTED(later_names, name) && !(gpu_shader4_ && LISTED(gpu_shader4_names, name)) &&
           !(texture_array_ && LISTED(texture_array_names, name));
}

std::string rewriter::ident(size_t &k, size_t end)
{
    const std::string &name = toks_[k].text;
    if (name == "attribute" && stage_ == MGL_VERTEX) return "in";
    if (name == "varying" && gpu_shader4_ && stage_ == MGL_FRAGMENT && k + 1 < end && toks_[k + 1].text == "out") return "";
    if (name == "varying") return stage_ == MGL_VERTEX ? "out" : "in";
    if (name == "main") return "mgl_user_main";
    if (name == "unsigned" && gpu_shader4_) {
        if (k + 1 < end && toks_[k + 1].text == "int") ++k;
        return "uint";
    }
    if ((name == "round" || name == "truncate") && gpu_shader4_ && !functions_.count(name) && k + 1 < end && toks_[k + 1].text == "(")
        return name == "round" ? name : "trunc";
    if (is_later(name)) return name + renamed;
    if (name == "length") {
        const token &next = toks_[k + 1];
        if (next.k == END ? k && toks_[k - 1].text == "." : next.k == PUNCT && next.text != "(" && next.text != "{") return name + renamed;
    }
    for (const auto &f : texture_functions)
        if (name == f.from) {
            if (!strncmp(f.to, "mgl_", 4)) wrappers_.insert(f.to);
            return f.to;
        }
    if (const char *to = gpu_shader4_ || (texture_array_ && name.find("DArray") != std::string::npos) ? shader4_function(name) : nullptr) {
        if (!strncmp(to, "mgl_", 4)) wrappers_.insert(to);
        return to;
    }
    if (LISTED(vulkan_names, name)) return name + renamed;
    if (name == "ftransform" && stage_ == MGL_VERTEX && k + 2 < end && toks_[k + 1].text == "(" && toks_[k + 2].text == ")") {
        k += 2;
        inputs_.insert("mgl_Vertex");
        return "(mgl_ModelViewProjectionMatrix * mgl_Vertex)";
    }
    if (name == "sampler2DRect" || name == "sampler2DRectShadow" || (gpu_shader4_ && (name == "isampler2DRect" || name == "usampler2DRect"))) {
        size_t at = k + 1;
        while (toks_[at].k == IDENT) {
            const std::string &one = toks_[at].text;
            rect_.insert(is_later(one) || LISTED(vulkan_names, one) ? one + renamed : one);
            int depth = 0;
            for (++at; toks_[at].k != END && (depth || (toks_[at].text != "," && toks_[at].text != ";" && toks_[at].text != ")")); ++at)
                depth += toks_[at].text == "[" || toks_[at].text == "(" ? 1 : toks_[at].text == "]" || toks_[at].text == ")" ? -1 : 0;
            if (toks_[at].text != "," || toks_[at + 1].k != IDENT || toks_[at + 2].k == IDENT) break;
            ++at;
        }
        return name == "sampler2DRectShadow" ? "sampler2DShadow" : name.substr(0, name.size() - 4);
    }
    if (const block *b = find_block_type(name)) {
        block_types_.insert(b->gl);
        return b->type_mgl;
    }
    if (name.compare(0, 3, "gl_")) return name;
    if (name == "gl_InstanceIDARB") return "gl_InstanceID";
    if (name == "gl_Position") {
        writes_position_ = true;
        if (k > 0 && toks_[k - 1].text == "invariant") invariant_position_ = true;
        return name;
    }
    if (name == "gl_MaxLights" || name == "gl_MaxClipPlanes" || name == "gl_MaxTextureUnits" || name == "gl_MaxTextureCoords")
        return "8";
    if (name == "gl_MaxCombinedTextureImageUnits") return "16";
    if (name == "gl_FragData" && stage_ == MGL_FRAGMENT) {
        if (frag_data_dynamic_) return "mgl_FragData";
        int index = atoi(toks_[k + 2].text.c_str());
        frag_data_.insert(index);
        k += 3;
        return "mgl_FragData" + std::to_string(index);
    }
    if (const block *b = find_block(name)) {
        size_t j = k + 1;
        std::string index;
        if (b->array) {
            if (j >= end || toks_[j].text != "[") return name;
            size_t close = match(j, end);
            index = expression(j + 1, close);
            j = close + 1;
        }
        if (j + 1 < end && toks_[j].text == "." && toks_[j + 1].k == IDENT) {
            for (const member &m : b->members)
                if (toks_[j + 1].text == m.name) {
                    std::string e = m.expr;
                    for (size_t at = e.find('$'); at != std::string::npos; at = e.find('$', at + index.size()))
                        e.replace(at, 1, index);
                    k = j + 1;
                    return e;
                }
        }
        block_types_.insert(b->gl);
        block_functions_.insert(b->gl);
        k = j - 1;
        return std::string(b->function) + "(" + index + ")";
    }
    for (const variable &v : variables)
        if (name == v.gl && v.stage == stage_) {
            if (v.r == INPUT) {
                inputs_.insert(v.mgl);
                info.reads |= v.varying;
            } else if (v.r == OUTPUT) {
                outputs_.insert(v.mgl);
                info.writes |= v.varying;
            } else {
                globals_.insert(v.mgl);
            }
            return v.mgl;
        }
    for (const char *m : matrices)
        for (const char *form : matrix_forms)
            if (name == std::string("gl_") + m + form) return std::string("mgl_") + m + form;
    if (name == "gl_NormalMatrix" || name == "gl_TextureEnvColor" || name == "gl_ClipPlane" || name == "gl_NormalScale" ||
        name == "gl_EyePlaneS" || name == "gl_EyePlaneT" || name == "gl_EyePlaneR" || name == "gl_EyePlaneQ" ||
        name == "gl_ObjectPlaneS" || name == "gl_ObjectPlaneT" || name == "gl_ObjectPlaneR" || name == "gl_ObjectPlaneQ")
        return "m" + name;
    return name;
}

/* A bindable uniform is a uniform block of its own. */
std::string rewriter::bindable(size_t &k, size_t end)
{
    size_t at = k + 2, stop = at;
    int depth = 0;
    for (; stop < end; ++stop) {
        const std::string &s = toks_[stop].text;
        if (s == "{" || s == "[" || s == "(") ++depth;
        if (s == "}" || s == "]" || s == ")") --depth;
        if (s == ";" && !depth) break;
    }
    while (at < stop && LISTED(qualifiers, toks_[at].text)) ++at;
    std::string out, type;
    if (at < stop && toks_[at].text == "struct") {
        size_t open = at + 1;
        type = toks_[open].text == "{" ? "mgl_Struct" + std::to_string(at) : toks_[open++].text;
        size_t close = match(open, stop);
        out = " struct " + type + expression(open, close + 1) + ";";
        at = close + 1;
    } else if (at < stop) {
        size_t after = at + 1;
        if (after < stop && toks_[after].text == "[") after = match(after, stop) + 1;
        type = expression(at, after);
        at = after;
    }
    while (at < stop) {
        size_t next = at;
        for (depth = 0; next < stop; ++next) {
            const std::string &s = toks_[next].text;
            if (s == "[" || s == "(") ++depth;
            if (s == "]" || s == ")") --depth;
            if (s == "," && !depth) break;
        }
        out += " layout(std140) uniform mgl_Bindable_" + toks_[at].text + " {" + type + " " + expression(at, next) + "; };";
        at = next + 1;
    }
    k = stop;
    return out;
}

std::string rewriter::expression(size_t a, size_t b)
{
    std::string out;
    for (size_t k = a; k < b; ++k) {
        const token &t = toks_[k];
        out += t.pre;
        if (t.k == IDENT) {
            size_t stop;
            if (bindable_ && t.text == "bindable" && k + 2 < b && toks_[k + 1].text == "uniform") {
                out += bindable(k, b);
                continue;
            }
            std::string matrices = matrix_array(k, b, &stop);
            if (!matrices.empty()) {
                out += matrices;
                k = stop;
                continue;
            }
            if (redeclaration(k, b, &stop)) {
                for (size_t j = k + 1; j <= stop; ++j) out += toks_[j].pre;
                k = stop;
                continue;
            }
            out += ident(k, b);
        } else if (t.k == DIRECTIVE) {
            out += directive(t);
        } else {
            out += t.text;
        }
    }
    return out;
}

void rewriter::merge(const rewriter &o)
{
    inputs_.insert(o.inputs_.begin(), o.inputs_.end());
    outputs_.insert(o.outputs_.begin(), o.outputs_.end());
    globals_.insert(o.globals_.begin(), o.globals_.end());
    wrappers_.insert(o.wrappers_.begin(), o.wrappers_.end());
    block_types_.insert(o.block_types_.begin(), o.block_types_.end());
    block_functions_.insert(o.block_functions_.begin(), o.block_functions_.end());
    frag_data_.insert(o.frag_data_.begin(), o.frag_data_.end());
    rect_.insert(o.rect_.begin(), o.rect_.end());
    writes_position_ |= o.writes_position_;
    info.reads |= o.info.reads;
    info.writes |= o.info.writes;
}

std::string rewriter::directive(const token &t)
{
    size_t after;
    std::string word = directive_word(t.text, &after);
    if (word == "version") return "";
    if (word == "extension") {
        for (const char *e : stripped_extensions)
            if (t.text.find(e) != std::string::npos) return "";
        return t.text;
    }
    if (word != "define" && word != "if" && word != "elif" && word != "ifdef" && word != "ifndef") return t.text;
    rewriter body(stage_, t.text.substr(after), extra_);
    body.version_ = version_;
    body.compat_ = compat_;
    body.gpu_shader4_ = gpu_shader4_;
    body.texture_array_ = texture_array_;
    body.functions_ = functions_;
    body.frag_data_dynamic_ = frag_data_dynamic_;
    std::string text;
    size_t last = body.toks_.size() - 1;
    for (size_t k = 0; k < last; ++k) {
        const token &x = body.toks_[k];
        text += x.pre;
        if (x.k == IDENT && x.text == "__VERSION__") text += std::to_string(version_);
        else if (x.k == IDENT && word == "define") text += body.ident(k, last);
        else if (x.k == IDENT && LISTED(defined_extensions, x.text)) text += "GL_ARB_texture_rectangle"; /* glslang defines this one */
        else text += x.text;
    }
    text += body.toks_.back().pre;
    merge(body);
    return t.text.substr(0, after) + text;
}

bool rewriter::writes_colors() const
{
    for (const auto &v : varyings)
        if ((info.writes & v.bit) && v.bit <= VARYING_BACK_SECONDARY) return true;
    return false;
}

const char *rewriter::color0() const
{
    if (outputs_.count("mgl_FragColor") && !(idle_ & COLOR_OUTPUT)) return "mgl_FragColor";
    return (frag_data_.count(0) || frag_data_dynamic_) && !(idle_ & DATA_OUTPUTS) ? "mgl_FragData0" : nullptr;
}

std::string rewriter::epilogue() const
{
    std::string e = "void main()\n{\n";
    if (stage_ == MGL_VERTEX) {
        unsigned declared = info.writes | extra_;
        for (const auto &v : varyings) {
            if (!(declared & v.bit)) continue;
            if (v.bit == VARYING_TEXCOORD) e += "    for (int i = 0; i < 8; ++i) mgl_TexCoord[i] = vec4(0.0);\n";
            else e += std::string("    ") + v.name + " = " + v.type + "(0.0);\n";
        }
        e += "    mgl_user_main();\n" + matrix_copies_;
        if (writes_colors()) {
            e += "    if (mgl_ColorClamp.x != 0.0) {\n";
            for (const auto &v : varyings)
                if ((info.writes & v.bit) && v.bit <= VARYING_BACK_SECONDARY)
                    e += std::string("        ") + v.name + " = clamp(" + v.name + ", 0.0, 1.0);\n";
            e += "    }\n";
        }
    } else {
        e += matrix_copies_ + "    mgl_user_main();\n";
        if (frag_data_dynamic_ && !(idle_ & DATA_OUTPUTS))
            for (int k = 0; k < 8; ++k) e += "    mgl_FragData" + std::to_string(k) + " = mgl_FragData[" + std::to_string(k) + "];\n";
        if (const char *color = color0()) e += std::string("    if (mgl_alpha_testing) mgl_alpha_test(") + color + ".a);\n";
    }
    return e + "}\n";
}

std::string rewriter::blocks_source() const
{
    std::string s;
    std::set<std::string> types;
    for (const block &b : blocks()) {
        if (!block_types_.count(b.gl) || types.count(b.type_mgl)) continue;
        types.insert(b.type_mgl);
        s += std::string("struct ") + b.type_mgl + "\n{\n";
        for (const member &m : b.members) s += std::string("    ") + m.type + " " + m.name + ";\n";
        s += "};\n";
    }
    for (const block &b : blocks()) {
        if (!block_functions_.count(b.gl)) continue;
        s += std::string(b.type_mgl) + " " + b.function + "(" + (b.array ? "int i" : "") + ")\n{\n    return " + b.type_mgl + "(";
        for (size_t k = 0; k < b.members.size(); ++k) {
            std::string e = b.members[k].expr;
            for (size_t at = e.find('$'); at != std::string::npos; at = e.find('$', at + 1)) e.replace(at, 1, "i");
            s += (k ? ", " : "") + e;
        }
        s += ");\n}\n";
    }
    return s;
}

std::string rewriter::run()
{
    std::string body = expression(0, toks_.size() - 1) + toks_.back().pre;
    std::string tail = has_main_ ? epilogue() : "";
    std::string support;
    if (stage_ == MGL_FRAGMENT && color0())
        support += "void mgl_alpha_test(float a)\n{\n"
                   "    int f = int(mgl_AlphaRef.y) - 512;\n"
                   "    float r = clamp(mgl_AlphaRef.x, 0.0, 1.0);\n"
                   "    if (!(f == 7 || (f == 1 && a < r) || (f == 2 && a == r) || (f == 3 && a <= r) || (f == 4 && a > r) ||\n"
                   "          (f == 5 && a != r) || (f == 6 && a >= r)))\n"
                   "        discard;\n}\n";
    for (const std::string &w : wrappers_) {
        if (w.compare(0, 10, "mgl_shadow")) continue;
        support += "vec4 mgl_DepthColor(float d) { return vec4(vec3(d), 1.0); }\n";
        break;
    }
    for (const std::string &w : wrappers_) {
        const std::string known = wrapper_source(w, stage_);
        support += known;
        if ((gpu_shader4_ || texture_array_ || known.empty()) && (!w.compare(0, 10, "mgl_shadow") || !w.compare(0, 8, "mgl_rect")) &&
            w != "mgl_rectSize" && w.compare(0, 13, "mgl_rectFetch"))
            support += shader4_source(w, stage_, !known.empty());
    }
    std::string structs = blocks_source();

    std::string h = "#version 150\n";
    if (stage_ == MGL_VERTEX) {
        static const char *const inputs[][2] = {
            {"mgl_Vertex", "vec4"}, {"mgl_Normal", "vec3"}, {"mgl_Color", "vec4"}, {"mgl_SecondaryColor", "vec4"},
            {"mgl_FogCoord", "float"}, {"mgl_MultiTexCoord0", "vec4"}, {"mgl_MultiTexCoord1", "vec4"},
            {"mgl_MultiTexCoord2", "vec4"}, {"mgl_MultiTexCoord3", "vec4"}, {"mgl_MultiTexCoord4", "vec4"},
            {"mgl_MultiTexCoord5", "vec4"}, {"mgl_MultiTexCoord6", "vec4"}, {"mgl_MultiTexCoord7", "vec4"},
        };
        for (const auto &i : inputs)
            if (inputs_.count(i[0])) h += std::string("in ") + i[1] + " " + i[0] + ";\n";
        if (writes_position_ && !invariant_position_) h += "invariant gl_Position;\n";
    }
    unsigned declared = stage_ == MGL_VERTEX ? (info.writes | extra_) : info.reads;
    for (const auto &v : varyings)
        if (declared & v.bit)
            h += std::string(stage_ == MGL_VERTEX ? "out " : "in ") + v.type + " " + v.name +
                 (v.bit == VARYING_TEXCOORD ? "[8];\n" : ";\n");
    if (stage_ == MGL_VERTEX && writes_colors()) h += "uniform vec4 mgl_ColorClamp;\n";
    if (stage_ == MGL_FRAGMENT) {
        const std::string color = idle_ & COLOR_OUTPUT ? "vec4 " : "out vec4 ", data = idle_ & DATA_OUTPUTS ? "vec4 " : "out vec4 ";
        if (outputs_.count("mgl_FragColor")) h += color + "mgl_FragColor;\n";
        for (int k : frag_data_) h += data + "mgl_FragData" + std::to_string(k) + ";\n";
        if (frag_data_dynamic_) {
            for (int k = 0; k < 8; ++k) h += data + "mgl_FragData" + std::to_string(k) + ";\n";
            h += "vec4 mgl_FragData[8];\n";
        }
        if (color0()) h += "layout(constant_id = 0) const bool mgl_alpha_testing = false;\n";
    }
    for (const std::string &g : globals_) h += "vec4 " + g + ";\n";
    std::set<std::string> used;
    names_in(body, used);
    names_in(support, used);
    names_in(structs, used);
    for (const std::string &n : used) {
        std::string d = uniform_decl(n);
        if (!d.empty()) h += d + "\n";
    }
    return h + structs + support + "#line 0\n" + body + "\n" + tail;
}

}

bool legacy_source(const std::string &source, int *version)
{
    std::vector<token> t = lex(source);
    std::string profile;
    int v = parse_version(t, &profile);
    if (version) *version = v;
    return v < 140 || profile == "compatibility";
}

stage_info scan(int stage, const std::string &source)
{
    rewriter r(stage, source, 0);
    r.run();
    return r.info;
}

std::string rewrite(int stage, const std::string &source, unsigned extra_outputs, std::set<std::string> *rect, unsigned idle_outputs)
{
    rewriter r(stage, source, extra_outputs);
    r.idle_ = idle_outputs;
    std::string out = r.run();
    if (rect) rect->insert(r.rect_.begin(), r.rect_.end());
    return out;
}

std::string rename_vulkan_words(const std::string &source)
{
    std::string out;
    size_t from = 0;
    int depth = 0, layout = 0;
    for (size_t i = 0, n = source.size(); i < n;) {
        const unsigned char c = (unsigned char)source[i];
        if (c == '/' && i + 1 < n && (source[i + 1] == '/' || source[i + 1] == '*')) {
            const bool line = source[i + 1] == '/';
            const size_t end = source.find(line ? "\n" : "*/", i + 2);
            i = end == std::string::npos ? n : end + (line ? 0 : 2);
        } else if (isalpha(c) || c == '_') {
            const size_t start = i;
            while (i < n && (isalnum((unsigned char)source[i]) || source[i] == '_')) ++i;
            const std::string word = source.substr(start, i - start);
            if (word == "layout") layout = depth + 1;
            if (!LISTED(vulkan_names, word) || (layout && word == "shared")) continue;
            out.append(source, from, i - from);
            out += renamed;
            from = i;
        } else {
            while (i < n && isalnum((unsigned char)source[i])) ++i;
            if (c == '(') ++depth;
            if (c == ')' && depth-- == layout) layout = 0;
            if (i < n && !isalnum(c)) ++i;
        }
    }
    return from ? out.append(source, from, std::string::npos) : source;
}

std::string given_name(const std::string &name)
{
    const size_t n = strlen(renamed);
    std::string out;
    for (size_t at = 0; at < name.size();) {
        size_t end = name.find_first_of(".[", at + 1);
        if (end == std::string::npos) end = name.size();
        std::string part = name.substr(at, end - at);
        const size_t dot = part[0] == '.', size = part.size();
        if (size > n + dot && part.compare(size - n, n, renamed) == 0) {
            const std::string word = part.substr(dot, size - n - dot);
            if (word == "length" || LISTED(later_names, word) || LISTED(vulkan_names, word)) part.resize(size - n);
        }
        out += part;
        at = end;
    }
    return out;
}

/* glslang refuses an output with a value where it is declared, which Apple's compiler takes: main sets the value instead.
   The text comes here after the preprocessor. */
std::string start_outputs(const std::string &source)
{
    std::vector<token> t = lex(source);
    std::string values, out;
    size_t body = 0;
    int depth = 0;
    bool output = false;
    for (size_t k = 0; t[k].k != END; ++k) {
        const std::string &x = t[k].text;
        if (t[k].k == DIRECTIVE) continue;
        if (x == "(" || x == "[" || x == "{") {
            size_t name = k;
            if (!depth++ && x == "{")
                while (name && t[name].text != "(" && t[name].text != ";" && t[name].text != "}") --name;
            if (name && name < k && t[name].text == "(" && t[name - 1].text == "main") body = k;
        } else if (x == ")" || x == "]" || x == "}") {
            if (!--depth && x == "}") output = false;
        } else if (!depth && (x == ";" || x == "out")) {
            output = x == "out";
        } else if (!depth && output && x == "=" && k) {
            size_t name = k - 1;
            while (name && t[name].text == "]")
                do --name;
                while (name && t[name + 1].text != "[");
            values += " " + t[name].text + " =";
            t[k].text.clear();
            for (int inside = 0; t[k + 1].k != END; ++k) {
                std::string &v = t[k + 1].text;
                if (!inside && (v == "," || v == ";")) break;
                inside += v == "(" || v == "[" || v == "{" ? 1 : v == ")" || v == "]" || v == "}" ? -1 : 0;
                values += " " + v;
                v.clear();
            }
            values += ";";
        }
    }
    if (!body || values.empty()) return source;
    t[body].text += values;
    for (const token &part : t) out += part.pre + part.text;
    return out;
}

}
