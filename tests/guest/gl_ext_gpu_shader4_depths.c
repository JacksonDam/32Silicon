#define GL_SILENCE_DEPRECATION
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdio.h>
#include <string.h>

// Depth lookups in cubes, arrays and rectangles, integer rectangles and names a shader takes for its functions, in GLSL 1.10 with
// EXT_gpu_shader4. Every depth texture is 0.25 on its left and 0.75 on its right, in odd layers and faces the other way round.
// Those of one-dimensional arrays are only linked.
enum { SIZE = 16, LAYERS = 4 };
static const struct {
    const char *name, *type;
    GLenum target;
} samplers[] = {
    {"h1", "sampler1DShadow", GL_TEXTURE_1D}, {"h2", "sampler2DShadow", GL_TEXTURE_2D}, {"a1", "sampler1DArrayShadow", GL_TEXTURE_1D_ARRAY_EXT},
    {"a2", "sampler2DArrayShadow", GL_TEXTURE_2D_ARRAY_EXT}, {"hc", "samplerCubeShadow", GL_TEXTURE_CUBE_MAP},
    {"hr", "sampler2DRectShadow", GL_TEXTURE_RECTANGLE_ARB}, {"ri", "isampler2DRect", GL_TEXTURE_RECTANGLE_ARB},
    {"ru", "usampler2DRect", GL_TEXTURE_RECTANGLE_ARB}, {"p1", "sampler1DArray", GL_TEXTURE_1D_ARRAY_EXT},
    {"p2", "sampler2DArray", GL_TEXTURE_2D_ARRAY_EXT},
};
enum { SAMPLERS = sizeof(samplers) / sizeof(*samplers) };
static const char *const calls[] = {
    "shadowCube(hc, vec4(1, 0.2, 0.5, 0.5))", "shadowCube(hc, vec4(1, 0.2, -0.5, 0.5))", "shadowCube(hc, vec4(-1, 0.2, 0.5, 0.5))",
    "shadowCubeGrad(hc, vec4(0.5, 0.2, 1, 0.5), vec3(0.01), vec3(0.01))", "shadowCubeGrad(hc, vec4(-0.5, 0.2, 1, 0.5), vec3(0.01), vec3(0.01))",
    "shadow2DGrad(h2, vec3(0.8, 0.3, 0.5), vec2(0.01, 0), vec2(0, 0.01))", "shadow2DGrad(h2, vec3(0.3, 0.3, 0.5), vec2(0.01, 0), vec2(0, 0.01))",
    "shadow2DProjGrad(h2, vec4(1.6, 0.6, 1, 2), vec2(0.01, 0), vec2(0, 0.01))", "shadow2DGradOffset(h2, vec3(0.4, 0.3, 0.5), vec2(0.01), vec2(0.01), ivec2(3, 0))",
    "shadow2DProjGradOffset(h2, vec4(1.1, 0.6, 1, 2), vec2(0.01), vec2(0.01), ivec2(-3, 0))", "shadow2DOffset(h2, vec3(0.4, 0.3, 0.5), ivec2(3, 0), 0.0)",
    "shadow1DGrad(h1, vec3(0.8, 0, 0.5), 0.01, 0.01)", "shadow1DGradOffset(h1, vec3(0.6, 0, 0.5), 0.01, 0.01, -3)",
    "shadow1DArray(a1, vec3(0.8, 0, 0.5))", "shadow1DArray(a1, vec3(0.8, 1, 0.5))", "shadow1DArray(a1, vec3(0.3, 2, 0.5), 0.0)",
    "shadow1DArrayLod(a1, vec3(0.3, 3, 0.5), 0.0)", "shadow1DArrayGrad(a1, vec3(0.8, 2, 0.5), 0.01, 0.01)",
    "shadow1DArrayOffset(a1, vec3(0.4, 0, 0.5), 3)", "shadow1DArrayLodOffset(a1, vec3(0.4, 1, 0.5), 0.0, 3)",
    "shadow1DArrayGradOffset(a1, vec3(0.6, 0, 0.5), 0.01, 0.01, -3)", "shadow2DArray(a2, vec4(0.8, 0.3, 0, 0.5))",
    "shadow2DArray(a2, vec4(0.8, 0.3, 3, 0.5))", "shadow2DArrayGrad(a2, vec4(0.3, 0.3, 1, 0.5), vec2(0.01), vec2(0.01))",
    "shadow2DArrayOffset(a2, vec4(0.4, 0.3, 2, 0.5), ivec2(3, 0))", "shadow2DArrayGradOffset(a2, vec4(0.6, 0.3, 1, 0.5), vec2(0.01), vec2(0.01), ivec2(-3, 0))",
    "shadow2DRect(hr, vec3(12.5, 3.5, 0.5))", "shadow2DRectProj(hr, vec4(8.0, 6.0, 1, 2))", "shadow2DRectGrad(hr, vec3(12.5, 3.5, 0.5), vec2(1, 0), vec2(0, 1))",
    "shadow2DRectProjGrad(hr, vec4(8.0, 6.0, 1, 2), vec2(1, 0), vec2(0, 1))", "shadow2DRectOffset(hr, vec3(6.5, 3.5, 0.5), ivec2(3, 0))",
    "shadow2DRectProjOffset(hr, vec4(21, 7, 1, 2), ivec2(-4, 0))", "shadow2DRectGradOffset(hr, vec3(6.5, 3.5, 0.5), vec2(1, 0), vec2(0, 1), ivec2(3, 0))",
    "vec4(texture2DRect(ri, vec2(5.5, 7.5))) / -255.0", "vec4(texelFetch2DRect(ri, ivec2(3, 4))) / -255.0", "vec4(texelFetch2DRectOffset(ri, ivec2(3, 4), ivec2(1, 2))) / -255.0",
    "vec4(texture2DRectProj(ru, vec3(11, 15, 2))) / 255.0", "vec4(texture2DRectOffset(ru, vec2(5.5, 7.5), ivec2(1, -2))) / 255.0",
    "vec4(texelFetch2DRect(ru, ivec2(3, 4)) + 1u) / 255.0", "vec4(vec2(textureSize2DRect(ru, 0)) / 255.0, 0, 1)",
    "texture1DArray(p1, vec2(0.6, 2))", "texture1DArrayLod(p1, vec2(0.6, 1), 1.0)", "texture2DArrayLod(p2, vec3(0.6, 0.3, 3), 2.0)", "texture2DArrayLod(p2, vec3(0.6, 0.3, 1), 0.0)",
    "vec4(round(0.7), truncate(-0.7) + 1.0, round(1.2) * 0.5, 1)",
};

static GLuint compiled(GLenum stage, const char *const *text, int count)
{
    GLuint name = glCreateShader(stage);
    GLint ok = 0;
    glShaderSource(name, count, (const GLchar **)text, NULL);
    glCompileShader(name);
    glGetShaderiv(name, GL_COMPILE_STATUS, &ok);
    return ok ? name : 0;
}

static GLuint linked(const char *head, const char *functions, const char *call)
{
    static const char *vertex = "void main() { gl_Position = gl_Vertex; }\n";
    char types[1024] = "";
    const char *text[] = {head, types, functions, call ? "void main() { gl_FragColor = " : "", call ? call : "", call ? "; }\n" : ""};
    for (int k = 0; k < SAMPLERS; ++k)
        if (call && strstr(call, samplers[k].name)) snprintf(types + strlen(types), sizeof(types) - strlen(types), "uniform %s %s;\n", samplers[k].type, samplers[k].name);
    GLuint v = compiled(GL_VERTEX_SHADER, &vertex, 1), f = compiled(GL_FRAGMENT_SHADER, text, 6), name = glCreateProgram();
    GLint ok = 0;
    if (!f) return 0;
    glAttachShader(name, v);
    glAttachShader(name, f);
    glLinkProgram(name);
    glGetProgramiv(name, GL_LINK_STATUS, &ok);
    return ok ? name : 0;
}

static void drawn(const char *what, GLuint program)
{
    unsigned char p[4] = {0};
    if (!program || strstr(what, "1DArray")) {
        printf("%s: %s\n", what, program ? "ok" : "refused");
        return;
    }
    glUseProgram(program);
    for (int k = 0; k < SAMPLERS; ++k) glUniform1i(glGetUniformLocation(program, samplers[k].name), k);
    glRecti(-1, -1, 1, 1);
    glUseProgram(0);
    glReadPixels(1, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    printf("%s: %02x %02x %02x %02x\n", what, p[0], p[1], p[2], p[3]);
}

int main(void)
{
    const CGLPixelFormatAttribute attributes[] = {kCGLPFAAccelerated, kCGLPFAColorSize, 24, kCGLPFAAlphaSize, 8, 0};
    CGLPixelFormatObj format;
    CGLContextObj context;
    GLint screens;
    GLuint buffer, color, textures[SAMPLERS];
    static float depths[LAYERS * SIZE * SIZE], other[SIZE * SIZE];
    static int numbers[4 * SIZE * SIZE];
    static unsigned char texels[4 * LAYERS * SIZE * SIZE];
    if (CGLChoosePixelFormat(attributes, &format, &screens) || CGLCreateContext(format, NULL, &context) || CGLSetCurrentContext(context)) return 1;
    glGenFramebuffersEXT(1, &buffer);
    glGenRenderbuffersEXT(1, &color);
    glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, color);
    glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_RGBA8, 4, 4);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, buffer);
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_RENDERBUFFER_EXT, color);
    glViewport(0, 0, 4, 4);

    for (int k = 0; k < LAYERS * SIZE * SIZE; ++k) depths[k] = (k % SIZE < SIZE / 2) == (k / (SIZE * SIZE) % 2 == 0) ? 0.25f : 0.75f;
    for (int k = 0; k < SIZE * SIZE; ++k) other[k] = 1 - depths[k];
    glGenTextures(SAMPLERS, textures);
    for (int k = 0; k < SAMPLERS; ++k) {
        const GLenum target = samplers[k].target;
        const int levels = k > 7;
        if (target == GL_TEXTURE_1D_ARRAY_EXT) continue;
        glActiveTexture(GL_TEXTURE0 + k);
        glBindTexture(target, textures[k]);
        glTexParameteri(target, GL_TEXTURE_MIN_FILTER, levels ? GL_NEAREST_MIPMAP_NEAREST : GL_NEAREST);
        glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        if (k < 6) {
            glTexParameteri(target, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_R_TO_TEXTURE);
            glTexParameteri(target, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
        }
    }
    glActiveTexture(GL_TEXTURE0);
    glTexImage1D(GL_TEXTURE_1D, 0, GL_DEPTH_COMPONENT24, SIZE, 0, GL_DEPTH_COMPONENT, GL_FLOAT, depths);
    glActiveTexture(GL_TEXTURE1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, SIZE, SIZE, 0, GL_DEPTH_COMPONENT, GL_FLOAT, depths);
    glActiveTexture(GL_TEXTURE3);
    glTexImage3D(GL_TEXTURE_2D_ARRAY_EXT, 0, GL_DEPTH_COMPONENT24, SIZE, SIZE, LAYERS, 0, GL_DEPTH_COMPONENT, GL_FLOAT, depths);
    glActiveTexture(GL_TEXTURE4);
    for (int k = 0; k < 6; ++k)
        glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + k, 0, GL_DEPTH_COMPONENT24, SIZE, SIZE, 0, GL_DEPTH_COMPONENT, GL_FLOAT, k % 2 ? other : depths);
    glActiveTexture(GL_TEXTURE5);
    glTexImage2D(GL_TEXTURE_RECTANGLE_ARB, 0, GL_DEPTH_COMPONENT24, SIZE, SIZE, 0, GL_DEPTH_COMPONENT, GL_FLOAT, depths);
    for (int k = 0; k < 4 * SIZE * SIZE; ++k) numbers[k] = k % 4 == 0 ? k / 4 % SIZE * 8 : k % 4 == 1 ? k / 4 / SIZE * 8 : k % 4 == 2 ? 77 : 255;
    glActiveTexture(GL_TEXTURE7);
    glTexImage2D(GL_TEXTURE_RECTANGLE_ARB, 0, GL_RGBA32UI_EXT, SIZE, SIZE, 0, GL_RGBA_INTEGER_EXT, GL_UNSIGNED_INT, numbers);
    for (int k = 0; k < 4 * SIZE * SIZE; ++k) numbers[k] = -numbers[k];
    glActiveTexture(GL_TEXTURE6);
    glTexImage2D(GL_TEXTURE_RECTANGLE_ARB, 0, GL_RGBA32I_EXT, SIZE, SIZE, 0, GL_RGBA_INTEGER_EXT, GL_INT, numbers);
    glActiveTexture(GL_TEXTURE9);
    for (int level = 0, size = SIZE; size; ++level, size /= 2) {
        for (int k = 0; k < LAYERS * size * size; ++k) {
            const int texel[4] = {k % size * 16, k / size % size * 16, k / (size * size) * 32 + level, 255};
            for (int i = 0; i < 4; ++i) texels[4 * k + i] = (unsigned char)texel[i];
        }
        glTexImage3D(GL_TEXTURE_2D_ARRAY_EXT, level, GL_RGBA8, size, size, LAYERS, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
    }

    static const char shader4[] = "#extension GL_EXT_gpu_shader4 : require\n#extension GL_ARB_texture_rectangle : enable\n";
    for (int k = 0; k < (int)(sizeof(calls) / sizeof(*calls)); ++k) drawn(calls[k], linked(shader4, "", calls[k]));

    drawn("functions of the shader", linked(shader4, "vec4 texelFetch(sampler2DArray sampler, vec3 at, float sample) { return texture2DArrayLod(sampler, at, sample); }\n"
                                            "float round(float a) { return a * 0.5; }\nfloat truncate(float a) { return a * 0.25; }\n",
                                            "texelFetch(p2, vec3(0.6, 0.3, 1), 1.0) * vec4(1, 1, 0, 1) + vec4(0, 0, round(0.4) + truncate(0.4), 0)"));
    drawn("a parameter of every kind", linked(shader4, "vec4 q(samplerCubeShadow a, sampler1DArrayShadow b, sampler2DArrayShadow c, isampler2DRect d, usampler2DRect e, samplerBuffer f)\n"
                                              "{ return vec4(0.2, 0.4, 0.6, 1); }\n", "vec4(0.2, 0.4, 0.6, 1)"));
    drawn("arrays by their extension", linked("#extension GL_EXT_texture_array : enable\n", "", "texture2DArray(p2, vec3(0.6, 0.3, 3)) * shadow2DArray(a2, vec4(0.8, 0.3, 0, 0.5))"));
    drawn("gradients by their extension", linked("#extension GL_ARB_shader_texture_lod : enable\n#extension GL_ARB_texture_rectangle : enable\n", "",
                                                 "shadow2DRectGradARB(hr, vec3(3.5, 3.5, 0.5), vec2(1, 0), vec2(0, 1)) + shadow1DGradARB(h1, vec3(0.8, 0, 0.5), 0.01, 0.01) * 0.5"));
    drawn("what is defined", linked("#ifdef GL_EXT_gpu_shader4\n#extension GL_EXT_gpu_shader4 : enable\n#define A 1.0\n#else\n#define A 0.0\n#endif\n"
                                    "#if defined(GL_EXT_bindable_uniform) && GL_ARB_draw_buffers\n#define B 1.0\n#else\n#define B 0.0\n#endif\n", "", "vec4(A, B, float(7 % 4) / 255.0, 1)"));
    drawn("an output with a name", linked(shader4, "varying out vec4 named;\nvoid main() { named = vec4(0.4, 0.6, 0.8, 1); }\n", NULL));
    printf("error %x\n", (unsigned)glGetError());
    return 0;
}
